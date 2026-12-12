// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/IntPoint.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

class SWidget;
struct FSceneCaptureRecordingOptions;

namespace UE::RealtimeRecorder
{
	class IVideoProducer;
}

namespace UE::SceneCaptureToolset::Recording
{
#if WITH_DEV_AUTOMATION_TESTS
	/** What a viewport frame source saw, for tests to bound. */
	struct FFrameSourceTestCounters
	{
		/** Ticks in which no window presented the viewport. */
		int32 HiddenSkips = 0;
		/** Ticks in which a window presented it. */
		int32 ShownTicks = 0;
	};
#endif

	/**
	 * The viewport a recording records: the Realtime Recorder producer that captures its presented frames, plus what the
	 * toolset itself needs of it (liveness, overlays for the indicator, warnings, a name). Created at Start and destroyed
	 * when the recording settles. Game thread.
	 */
	class IRecordingFrameSource
	{
	public:
		virtual ~IRecordingFrameSource() = default;

		/** Output frame size, fixed for the recording's life; later viewport sizes are scaled to it. */
		virtual FIntPoint GetOutputSize() const = 0;

		/**
		 * False once the viewport itself is gone: its widget or editor viewport destroyed, or its world torn down.
		 * A viewport that is only hidden, in no window or a minimized one, is still alive and records a gap.
		 */
		virtual bool IsAlive() const = 0;

		/** The producer delivering the viewport's presented frames. The same object on every call. */
		virtual TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> GetProducer() = 0;

		/** Once per recorder tick while capturing: notes whether a window presents the viewport, for the gap warning. */
		virtual void Tick() = 0;

		/** Appends warnings raised since the last call. */
		virtual void CollectWarnings(TArray<FString>& OutWarnings) = 0;

		/** Undoes what capture changed on the viewport, such as an editor viewport's realtime override. Idempotent. */
		virtual void Stop() = 0;

		/** Adds Widget over the recorded viewport, or does nothing if the host is gone. */
		virtual void AttachOverlay(const TSharedRef<SWidget>& Widget) = 0;
		virtual void DetachOverlay(const TSharedRef<SWidget>& Widget) = 0;

		/** The recorded viewport's top-right corner in desktop space, for placing the control window. */
		virtual TOptional<FVector2D> GetViewportTopRightOnScreen() const = 0;

		/** What is recorded, for the agent to confirm: an editor viewport's DisplayName, or the game viewport's world. */
		virtual FString GetViewportName() const
		{
			return FString();
		}

#if WITH_DEV_AUTOMATION_TESTS
		virtual FFrameSourceTestCounters GetCountersForTesting() const
		{
			return {};
		}
#endif
	};

	/**
	 * The output size for a viewport of ViewportSize: aspect kept, never upscaled, longest edge at most MaxResolution and
	 * CVarMax, fitted inside 4096x2304 so every H.264 encoder backend accepts it, each edge rounded down to even. Warns
	 * when CVarMax overrides MaxResolution and when the encoder limit clamps the size. The result can be under 2x2;
	 * callers reject that.
	 */
	FIntPoint ComputeRecordingOutputSize(FIntPoint ViewportSize, int32 MaxResolution, int32 CVarMax, TArray<FString>& OutWarnings);

	/**
	 * Resolves Options to a live, shown viewport. Null with OutError on failure. Validates the source, world and
	 * ViewportId; Options' numeric fields must already be valid. Game thread.
	 */
	[[nodiscard]] TUniquePtr<IRecordingFrameSource> CreateViewportFrameSource(const FSceneCaptureRecordingOptions& Options, FIntPoint& OutOutputSize, FString& OutError);
}
