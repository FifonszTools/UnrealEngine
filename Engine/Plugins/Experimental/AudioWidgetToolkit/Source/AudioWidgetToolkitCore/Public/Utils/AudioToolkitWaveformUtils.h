// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Math/Vector2D.h"
#include "Settings/AudioToolkitWaveformViewerWidgetSettings.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

namespace UE::Audio::WidgetToolkit
{
	// The frames of one channel that a waveform display draws, and where they sit in the display.
	struct FAudioToolkitWaveformSpan
	{
		// First frame of the view to draw.
		int32 StartFrame = 0;

		// Number of frames to draw from StartFrame.
		int32 NumFrames = 0;

		// Display slots left empty before the first drawn frame; set when the view holds less than the display.
		int32 OffsetFrames = 0;

		// Whether StartFrame is a trigger crossing.
		bool bTriggered = false;
	};

	namespace WaveformUtils
	{
		// Number of frames a display of InTimeWindowMs shows at InSampleRate, at least 2; 0 when either is not positive.
		UE_API int32 ComputeNumDisplayFrames(float InTimeWindowMs, uint32 InSampleRate);

		// Clamps a 1-based channel number to a 0-based index into a view with InNumChannels channels.
		UE_API int32 GetChannelIndex(int32 InChannel, uint32 InNumChannels);

		// Returns the latest frame in [1, InLastFrame] of InChannelIndex where the signal crosses InThreshold in InMode, or INDEX_NONE.
		// Rising: previous below and current at or above.
		// Falling: previous above and current at or below.
		UE_API int32 FindLatestTriggerFrame(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, EAudioToolkitWaveformTriggerMode InMode, float InThreshold, int32 InLastFrame);

		// Picks the frames to draw.
		// With a trigger, starts at the latest crossing that still has a full display of frames after it.
		// Without one, or when no such crossing exists, takes the newest frames and aligns them to the right edge.
		UE_API FAudioToolkitWaveformSpan SelectSpan(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, int32 InNumDisplayFrames, EAudioToolkitWaveformTriggerMode InMode, float InThreshold);

		// Vertical position of a sample in a display of InHeight: +1 at the top, -1 at the bottom, clamped to the display.
		UE_API float SampleToY(float InSample, float InHeight);

		// Builds the line points for InSpan in a display of InSize that holds InNumDisplayFrames frames, with frame slot S at S / InNumDisplayFrames of the width.
		// When there are more frames than two per pixel column, each column draws the minimum and maximum of its frames.
		UE_API void BuildPoints(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, const FAudioToolkitWaveformSpan& InSpan, int32 InNumDisplayFrames, const FVector2f& InSize, TArray<FVector2f>& OutPoints);

		// End of a time axis that starts at 0 and spans InTimeWindowMs, in InUnit.
		// Samples need InSampleRate; 0 without one.
		UE_API double GetTimeAxisEnd(float InTimeWindowMs, EAudioToolkitWaveformTimeUnit InUnit, uint32 InSampleRate);

		// Amplitude label in decibels of the value's distance from zero, with at most one decimal; "-inf" for silence.
		UE_API FString FormatAmplitudeDecibels(double InValue);
	}
}

#undef UE_API
