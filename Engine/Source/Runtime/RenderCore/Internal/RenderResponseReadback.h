// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PixelFormat.h"
#include "Math/IntPoint.h"
#include "RenderRequest.h"
#include "Templates/Function.h"
#include "Templates/Requires.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FRDGBuilder;

namespace UE::Renderer::Requests::Readback
{
	/** Pixels of a response output read back to the CPU. Data is only valid during the sink call. */
	struct FPixels
	{
		EPixelFormat Format = PF_Unknown;
		FIntPoint Size = FIntPoint::ZeroValue;
		int32 RowPitchInPixels = 0;
		const uint8* Data = nullptr;
	};

	/** Outcome of a readback. */
	struct FResult
	{
		/** Ok if the pixels were read back. Otherwise why not: the response's code if it wasn't Ok, or the readback's own failure. */
		EResultCode ResultCode = EResultCode::Ok;

		/** Why nothing was read back, empty otherwise. */
		FText Reason;

		/** Data is null if nothing was read back. */
		FPixels Pixels;

		/** The response's endpoint-specific data, empty if nothing was read back. */
		FInstancedStruct Data;

		bool HasPixels() const
		{
			return Pixels.Data != nullptr;
		}
	};

	/** Receives a readback's outcome. */
	struct FSink
	{
		FSink() = default;

		template <typename FunctorType UE_REQUIRES(std::is_invocable_v<FunctorType&, const FResult&>)>
		FSink(FunctorType&& InFunction, const void* InOwner = nullptr)
			: Function(Forward<FunctorType>(InFunction))
			, Owner(InOwner)
		{
		}

		/** Rendering thread. Called with the readback's outcome, on success or failure, usually at the end of a frame after the render.
		 *  Sinks get their outcomes in the order the readbacks were added, successes and failures alike, e.g. the samples of a capture in render
		 *  order: a readback still waiting for a response holds back later outcomes, for at most a few frames before it fails. Flush and Cancel
		 *  pass the outcomes they wait for without waiting for earlier readbacks of other requests or owners.
		 *  Copy the pixels before returning, the data pointer is only valid for the duration of the callback. Can't call Flush or Cancel.
		 */
		TUniqueFunction<void(const FResult&)> Function;

		/** Identifies who implements Function, e.g. a module, to cancel its readbacks before it unloads, see Cancel. */
		const void* Owner = nullptr;
	};

	/** Which response of a request a readback reads. */
	enum class EResponseSelection : uint8
	{
		/** The response of the next render enqueued after Add; queued responses of earlier renders are dropped. */
		Next,

		/** The newest queued response of a render enqueued before Add, or the next one if none is queued; older ones are dropped. */
		Latest,
	};

	/**
	 * Reads back the output of one of the request's responses, picked by Selection, and passes it to Sink. Call on game thread.
	 * For Next, call before enqueuing the render that answers the request, and add the request to that render's view family.
	 * If an earlier readback of the request still waits, this one reads the same response instead, regardless of Selection.
	 * Only responses still queued can be read; responses the client dequeued itself are gone.
	 * Output names the response texture to read; None reads the endpoint's primary output.
	 * Supports single-sample, uncompressed, single-plane color 2D texture outputs whose pixel size is a power of two.
	 */
	RENDERCORE_API void Add(const TSharedRef<const FRequest>& Request, FName Output, FSink&& Sink, EResponseSelection Selection = EResponseSelection::Next);

	/**
	 * Enqueues GPU copies of the queued responses, without waiting for them; the sinks get the pixels once the copies finished.
	 * Called on the rendering thread by the render broker's Finish, so the responses of each graph go to the readbacks added before it.
	 */
	RENDERCORE_API void ProcessResponses(FRDGBuilder& GraphBuilder);

	/**
	 * Game thread. Reads back the responses the renders enqueued so far answered, waiting for the GPU, fails the readbacks of
	 * Requests they didn't answer with Unavailable, and waits until the sinks of Requests got their outcome. Call it after enqueuing the renders
	 * that answer Requests. Readbacks of other requests stay pending, as their renders may not be enqueued yet.
	 */
	RENDERCORE_API void Flush(TConstArrayView<TSharedRef<const FRequest>> Requests);

	/**
	 * Game thread. Fails the readbacks whose sink has SinkOwner as its owner and still waits for a response with Unavailable, finishes
	 * the readbacks whose copy is in flight, and waits until their sinks got their outcome, e.g. before unloading the module implementing
	 * the sinks. Readbacks of other owners still waiting for a response stay pending. Does nothing without pending readbacks.
	 */
	RENDERCORE_API void Cancel(const FText& Reason, const void* SinkOwner);
}
