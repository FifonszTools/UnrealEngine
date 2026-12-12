// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/CriticalSection.h"
#include "Math/IntPoint.h"
#include "Math/IntRect.h"
#include "RealtimeRecorderTypes.h"
#include "RHIFwd.h"
#include "Templates/SharedPointer.h"

#include <atomic>

#define UE_API REALTIMERECORDER_API

class SViewport;
class UGameViewportClient;
class UTextureRenderTarget2D;

namespace UE::RealtimeRecorder
{
	/** Implemented by a recording; producers hand it their frames. */
	class IVideoFrameReceiver
	{
	public:
		virtual ~IVideoFrameReceiver() = default;

		/**
		 * Render thread. Source must be a resolved single-sample 2D texture (NumSamples == 1). Region is the part of Source
		 * to record, in Source's pixels. Source only needs to stay valid for the duration of the call: the recording copies
		 * the region before it returns.
		 */
		virtual void OnSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing) = 0;

		/** Render thread. Like OnSourceFrame_RenderThread, returning the push outcome and optional wait time in seconds. */
		virtual EPushFrameResult PushSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing, double* OutWaitedSeconds)
		{
			if (OutWaitedSeconds != nullptr)
			{
				*OutWaitedSeconds = 0.0;
			}
			OnSourceFrame_RenderThread(Source, Region, Timing);
			return EPushFrameResult::Accepted;
		}
	};

	/** A source of frames: a viewport, a render target, or anything a caller draws. */
	class IVideoProducer
	{
	public:
		virtual ~IVideoProducer() = default;

		/** Game thread. Begins delivering frames to Receiver, which the producer must hold weakly. */
		virtual bool Start(const TSharedRef<IVideoFrameReceiver, ESPMode::ThreadSafe>& Receiver, FString& OutError) = 0;

		/** Game thread. No frame is delivered after rendering commands enqueued before this call have run. */
		virtual void Stop() = 0;

		/** Game thread. The size frames have now, which a recording uses as its encode size when none is requested. */
		virtual FIntPoint GetSourceSize() const = 0;

		/** Game thread. False once the source is gone (for a viewport: closed), which stops the recording with EStopReason::ViewportClosed. */
		virtual bool IsSourceAlive() const = 0;

		/** Human-readable description of the video source for logging. */
		virtual FString GetDescription() const = 0;
	};

	/**
	 * A producer recording ViewportClient's own viewport (never GEngine->GameViewport, which in multi-client PIE points at
	 * whichever client the editor swapped in last). Game thread.
	 */
	[[nodiscard]] UE_API TSharedRef<IVideoProducer, ESPMode::ThreadSafe> MakeGameViewportProducer(UGameViewportClient& ViewportClient, ECapturePoint CapturePoint);

	/**
	 * A producer recording any Slate viewport widget (an editor viewport, for instance) as presented in its window, UI
	 * included. The recording stops with EStopReason::ViewportClosed when the widget is destroyed. Game thread.
	 */
	[[nodiscard]] UE_API TSharedRef<IVideoProducer, ESPMode::ThreadSafe> MakeSlateViewportProducer(const TSharedRef<SViewport>& ViewportWidget, const FString& Description);

	/** A producer reading RenderTarget once per engine tick, for composited or multi-camera views. Game thread. */
	[[nodiscard]] UE_API TSharedRef<IVideoProducer, ESPMode::ThreadSafe> MakeRenderTargetProducer(UTextureRenderTarget2D& RenderTarget);

	/**
	 * A producer whose frames the caller draws and pushes itself, for layers that composite overlays or pace frames on
	 * their own (with ETimingMode::Provided, each frame's SampleSeconds is its time in the recording).
	 */
	class FPushVideoProducer final : public IVideoProducer
	{
	public:
		/** Constructs a push producer reporting InSourceSize and InDescription. */
		FPushVideoProducer(FIntPoint InSourceSize, FString InDescription)
			: SourceSize(InSourceSize)
			, Description(MoveTemp(InDescription))
			, ReceiverState(MakeShared<FReceiverState, ESPMode::ThreadSafe>())
		{
		}

		/** Render thread. Hands Region of a single-sample 2D Source to the recording, returning the outcome and optional wait time. */
		UE_API EPushFrameResult Push_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing, double* OutWaitedSeconds = nullptr);

		/** Any thread. Ends the recording with EStopReason::ViewportClosed at its next tick. */
		void MarkSourceClosed()
		{
			bSourceAlive = false;
		}

		UE_API virtual bool Start(const TSharedRef<IVideoFrameReceiver, ESPMode::ThreadSafe>& Receiver, FString& OutError) override;
		UE_API virtual void Stop() override;

		virtual FIntPoint GetSourceSize() const override
		{
			return SourceSize;
		}

		virtual bool IsSourceAlive() const override
		{
			return bSourceAlive;
		}

		virtual FString GetDescription() const override
		{
			return Description;
		}

	private:
		struct FReceiverState
		{
			FCriticalSection Lock;
			TWeakPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> Receiver;
		};

		const FIntPoint SourceSize;
		const FString Description;
		/** Game-thread started flag; receiver changes are ordered onto the render thread via ReceiverState. */
		bool bStarted = false;
		TSharedRef<FReceiverState, ESPMode::ThreadSafe> ReceiverState;
		std::atomic<bool> bSourceAlive{ true };
	};
}

#undef UE_API
