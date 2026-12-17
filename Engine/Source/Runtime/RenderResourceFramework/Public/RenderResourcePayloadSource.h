// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "IO/IoBuffer.h"
#include "IO/IoDispatcherPriority.h"
#include "IO/IoHash.h"
#include "IO/IoStatus.h"
#include "RenderResourceHandle.h"
#include "Templates/Function.h"

enum class ERenderResourceRecordStatus : uint8
{
	Ok,
	/** No payload for the name yet, for example while its build runs; look again later or after the next notice. */
	NotFound,
	/** The record cannot be served, for example an empty cooked payload; not retried until a notice for the name. */
	Error,
};

/** What a payload's record says about it: the hash and size every later read of the payload is checked against. */
struct FRenderResourceRecord
{
	ERenderResourceRecordStatus Status = ERenderResourceRecordStatus::Error;
	/** Zero for cooked data, whose payload reference is resolved to its size alone; reads are then checked by size only. */
	FIoHash PayloadHash;
	uint64 PayloadSize = 0;
};

using FOnRenderResourceRead = TFunction<void(TIoStatusOr<FIoBuffer> Result)>;

/** A change notice: the payloads of these names changed; drop what is held for them and resolve them again. Render thread. */
using FOnRenderResourcesChanged = TFunction<void(TConstArrayView<FRenderResourceHandle> Names)>;

/** An issued read. Cancel is best effort: a cancelled read may still complete, and its completion must be dropped by the caller. */
class FRenderResourceReadRequest
{
public:
	FRenderResourceReadRequest() = default;

	/** A read cancelled through CancelFunction; what it captures lives as long as the request. */
	explicit FRenderResourceReadRequest(TFunction<void()>&& InCancelFunction)
		: CancelFunction(MoveTemp(InCancelFunction))
	{
	}

	void Cancel()
	{
		if (CancelFunction)
		{
			CancelFunction();
		}
	}

private:
	TFunction<void()> CancelFunction;
};

/** A read of a range of the payload Record describes; its bytes are checked against the record. */
struct FRenderResourceRead
{
	FRenderResourceHandle Handle;
	FRenderResourceRecord Record;
	uint64 Offset = 0;
	uint64 Size = 0;
	int32 Priority = IoDispatcherPriority_Medium;
	FOnRenderResourceRead OnRead;
};

/**
 * Serves the payloads of render resource handles: first the record, giving the payload's hash and size, then ranged reads checked against it, so a load never combines bytes of two payloads (a mismatch fails with EIoErrorCode::SignatureError).
 *
 * A name a loaded asset publishes resolves through the editor's name table to a DDC record that an edit replaces (see SubscribeToChanges); a location the DDC lost is rebuilt.
 * Any other handle is cooked data: the payload its loaded asset references, served while the asset's package stays loaded and checked by size only.
 *
 * A small payload is read whole on its first read and later reads are answered from those bytes (r.RenderResource.WholePayloadReadMaxSize); that is only a shortcut, never required.
 *
 * Any thread. Callbacks run on any thread, possibly before the call returns; they must only enqueue.
 */
class IRenderResourcePayloadSource
{
public:
	virtual ~IRenderResourcePayloadSource() = default;

	virtual FRenderResourceRecord ResolveRecord(const FRenderResourceHandle& Handle) = 0;

	/**
	 * Issues the reads of one pass of the caller together, as one submission where the storage allows it; each read keeps its own request and completion.
	 * Takes the OnRead of every read; OutRequests has one element per read, and the source writes the request of each read at its index.
	 */
	virtual void IssueReads(TArrayView<FRenderResourceRead> Reads, TArrayView<FRenderResourceReadRequest> OutRequests) = 0;
};

namespace UE::RenderResource
{
	/**
	 * The process's payload source: the editor's DDC source when it is active (WITH_EDITOR, uncooked data), otherwise the cooked source.
	 * Valid from the RenderResourceFramework module's startup until its shutdown.
	 */
	RENDERRESOURCEFRAMEWORK_API IRenderResourcePayloadSource& GetPayloadSource();

	/**
	 * Subscribes to change notices, which arrive on the render thread, between frames, in the order they were sent and in order with the other render commands of the same tick.
	 * Returns the id to unsubscribe with. Any thread, but not from inside a change callback.
	 */
	RENDERRESOURCEFRAMEWORK_API uint64 SubscribeToChanges(FOnRenderResourcesChanged&& OnChanged);

	/** Ends a subscription; no notice reaches it once this returns. Any thread, but not from inside a change callback. */
	RENDERRESOURCEFRAMEWORK_API void UnsubscribeFromChanges(uint64 SubscriptionId);
}
