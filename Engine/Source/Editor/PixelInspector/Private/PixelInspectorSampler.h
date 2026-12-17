// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "Templates/SharedPointer.h"
#include "PixelInspectorSubsystem.h"

class FEditorViewportClient;

namespace PixelInspector
{
class FPixelSamplerExtension;
struct FPixelSampleBatch;

/** Find a current editor viewport by its world-bound view-state identifier on the game thread. */
FEditorViewportClient* FindViewport(int32 Id);

/** Whether this deferred viewport reaches the sampler's post-processing capture point. Material validity is separate. */
bool CanSampleViewport(const FEditorViewportClient& Client);

/** Result of polling a sampling client. */
enum class EPixelSampleOutcome : uint8
{
	/** No request, or the request is still in flight. */
	Pending,
	Completed,
	/** The viewport closed or resized; the request is obsolete rather than failed. */
	Stale,
	TimedOut,
	/** Capture or decoding failed; the error describes the cause. */
	Failed
};

/** One independent game-thread sampling client, sharing capture/decoding code with other clients. */
class FPixelSampler
{
public:
	FPixelSampler() = default;
	FPixelSampler(const FPixelSampler&) = delete;
	FPixelSampler& operator=(const FPixelSampler&) = delete;

	/** Cancels this client's request; in-flight copy passes keep their readbacks alive, and engine exit drains synchronously. */
	~FPixelSampler();

	/** Validate and start a batch. Returns an empty string on success or a caller-facing error. */
	FString Start(int32 ViewportId, const TArray<FIntPoint>& Coordinates, bool bRenderIfNeeded);

	/** Poll without blocking. Any outcome other than Pending consumes the request into the outputs. */
	EPixelSampleOutcome Poll(TArray<FPixelInspectorSample>& OutSamples, FString& OutError);

	/** Cancel only this client's request. Staging resources remain alive until pending GPU work drains. */
	void Cancel();

	/** Whether this client has an unconsumed request. Canceled readbacks can still be draining. */
	bool IsSampling() const
	{
		return Batch.IsValid();
	}

	/** Whether Poll still has work: an unconsumed request, or render-thread readbacks that have not retired. */
	bool NeedsPolling() const;

private:
	/** Render-thread-owned readbacks for this client; allocated lazily. */
	TSharedPtr<FPixelSamplerExtension> Extension;

	/** Current request, with render-thread results published atomically. */
	TSharedPtr<FPixelSampleBatch> Batch;

	double StartTime = 0;
	bool bDrawIfNeeded = false;
	bool bDrawIssued = false;
};
}
