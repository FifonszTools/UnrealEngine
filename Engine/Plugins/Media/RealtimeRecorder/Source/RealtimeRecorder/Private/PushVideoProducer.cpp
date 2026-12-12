// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/ScopeLock.h"
#include "RecorderVideoProducer.h"
#include "RenderingThread.h"

namespace UE::RealtimeRecorder
{
	EPushFrameResult FPushVideoProducer::Push_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing, double* OutWaitedSeconds)
	{
		if (OutWaitedSeconds != nullptr)
		{
			*OutWaitedSeconds = 0.0;
		}
		TSharedPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> Pinned;
		{
			FScopeLock Lock(&ReceiverState->Lock);
			Pinned = ReceiverState->Receiver.Pin();
		}
		if (Pinned.IsValid() && Source != nullptr)
		{
			return Pinned->PushSourceFrame_RenderThread(Source, Region, Timing, OutWaitedSeconds);
		}
		return EPushFrameResult::NotAccepting;
	}

	bool FPushVideoProducer::Start(const TSharedRef<IVideoFrameReceiver, ESPMode::ThreadSafe>& InReceiver, FString& OutError)
	{
		if (bStarted)
		{
			OutError = TEXT("the push video producer is already started");
			return false;
		}
		bStarted = true;
		// Install the receiver on the render thread so any Push_RenderThread queued before a prior Stop drains
		// against the old receiver (which is no longer accepting) instead of leaking into the new recording.
		const TWeakPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> WeakReceiver = InReceiver;
		ENQUEUE_RENDER_COMMAND(RealtimeRecorderPushVideoStart)(
			[State = ReceiverState, WeakReceiver](FRHICommandListImmediate&)
			{
				FScopeLock Lock(&State->Lock);
				State->Receiver = WeakReceiver;
			});
		return true;
	}

	void FPushVideoProducer::Stop()
	{
		bStarted = false;
		ENQUEUE_RENDER_COMMAND(RealtimeRecorderPushVideoStop)(
			[State = ReceiverState](FRHICommandListImmediate&)
			{
				FScopeLock Lock(&State->Lock);
				State->Receiver.Reset();
			});
	}
}
