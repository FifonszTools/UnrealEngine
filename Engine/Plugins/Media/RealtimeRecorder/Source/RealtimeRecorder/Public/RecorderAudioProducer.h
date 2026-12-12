// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Templates/SharedPointer.h"

#define UE_API REALTIMERECORDER_API

class UWorld;
class USoundSubmix;

namespace UE::RealtimeRecorder
{
	/** Implemented by a recording; audio producers hand it PCM. */
	class IAudioReceiver
	{
	public:
		virtual ~IAudioReceiver() = default;

		/**
		 * Any thread, serialized (not called concurrently). Interleaved float PCM in [-1, 1]. FirstSampleSeconds is the
		 * FPlatformTime::Seconds() the first sample belongs to, on the same clock as video frame capture times.
		 */
		virtual void OnAudio(const float* Interleaved, int32 NumFrames, int32 NumChannels, int32 SampleRate, double FirstSampleSeconds) = 0;
	};

	/** A source of interleaved float PCM audio samples for a recording. */
	class IAudioProducer
	{
	public:
		virtual ~IAudioProducer() = default;

		/** Game thread. Begins delivering audio to Receiver, which the producer must hold weakly. */
		virtual bool Start(const TSharedRef<IAudioReceiver, ESPMode::ThreadSafe>& Receiver, FString& OutError) = 0;

		/** Stops delivering audio. Game thread. */
		virtual void Stop() = 0;

		/** Human-readable description of the audio source for logging. */
		virtual FString GetDescription() const = 0;
	};

	/**
	 * Audio from a submix of World's audio device (in the editor each PIE world has its own device). Submix null means
	 * the device's main submix. Keep explicit submixes connected throughout capture. Game thread.
	 */
	[[nodiscard]] UE_API TSharedRef<IAudioProducer, ESPMode::ThreadSafe> MakeSubmixAudioProducer(UWorld* World, USoundSubmix* Submix);
}

#undef UE_API
