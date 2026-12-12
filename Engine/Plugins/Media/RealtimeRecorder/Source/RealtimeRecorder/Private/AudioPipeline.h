// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Audio/AudioEncoder.h"
#include "Audio/Resources/AudioResourceCPU.h"
#include "Containers/Array.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "HAL/Runnable.h"
#include "RealtimeRecorderTypes.h"
#include "RecorderAudioProducer.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include <atomic>

class FEvent;
class FRunnableThread;

namespace UE::RealtimeRecorder
{
	/**
	 * Turns producer PCM into encoded packets on the recording's timeline.
	 *
	 * Audio is converted to 48 kHz stereo and laid out by sample count from the timeline's zero (the first video frame's
	 * capture time): samples from before zero are dropped and a late start is padded with silence. Each block's capture
	 * time is compared with where the sample count says it belongs; a drift beyond a threshold is corrected by
	 * inserting silence or dropping samples. When no audio arrives at all, silence is generated against the wall clock,
	 * so the MP4 muxer, which interleaves tracks, never waits on audio.
	 */
	class FAudioPipeline : public IAudioReceiver, public FRunnable, public TSharedFromThis<FAudioPipeline, ESPMode::ThreadSafe>
	{
	public:
		using FPacketHandler = TFunction<void(FEncodedAudioPacket&&)>;
		using FZeroQuery = TFunction<double()>;

		static constexpr int32 SampleRate = 48000;
		static constexpr int32 NumChannels = 2;

		/** Opens the encoder (game thread). Returns null with OutError when no encoder for Codec can open. */
		static TSharedPtr<FAudioPipeline, ESPMode::ThreadSafe> Create(EAudioCodec Codec, int32 BitrateKbps, FString& OutError);

		virtual ~FAudioPipeline() override;

		const FAudioStreamInfo& GetStreamInfo() const { return StreamInfo; }

		/** Starts the audio thread. GetZeroSeconds returns the timeline's zero, or a negative value until it is known. */
		bool Start(FZeroQuery InGetZeroSeconds, FPacketHandler InPacketHandler);

		/** Encodes what is buffered and joins the audio thread. */
		void StopAndFlush();

		/** Also writes the timeline's PCM, before encoding, to a float WAV at Path when stopping (diagnostics). */
		void SetDebugWavPath(const FString& Path) { DebugWavPath = Path; }

		void GetCounters(FRecordingCounters& InOutCounters) const;

		// IAudioReceiver
		virtual void OnAudio(const float* Interleaved, int32 NumFrames, int32 InNumChannels, int32 InSampleRate, double FirstSampleSeconds) override;

	private:
		struct FBlock
		{
			TArray<float> Stereo;
			double FirstSampleSeconds = 0.0;
		};

		FAudioPipeline() = default;

		// FRunnable
		virtual uint32 Run() override;
		virtual void Stop() override;

		void ProcessBlock(FBlock& Block);
		void AppendSilence(int64 NumFrames);
		void AppendSamples(const float* Stereo, int64 NumFrames);
		void EncodeStaged(bool bFlush);
		void WriteDebugWav() const;

		FAudioStreamInfo StreamInfo;
		TSharedPtr<TAudioEncoder<FAudioResourceCPU>> Encoder;
		int32 PrimingSamples = 0;

		FZeroQuery GetZeroSeconds;
		FPacketHandler PacketHandler;

		FCriticalSection BlocksLock;
		TArray<FBlock> PendingBlocks;
		// Resampler state of the producer thread.
		int32 LastInputRate = 0;
		double ResamplePosition = 0.0;
		float LastInputFrame[2] = { 0.0f, 0.0f };

		FEvent* WorkAvailable = nullptr;
		FRunnableThread* Thread = nullptr;
		std::atomic<bool> bStopRequested{ false };

		// Audio thread.
		bool bTimelineStarted = false;
		double ZeroSeconds = -1.0;
		int64 FramesOnTimeline = 0;
		double LastBlockArrivalSeconds = 0.0;
		TArray<float> Staged;
		FString DebugWavPath;
		TArray<float> DebugPcm;
		int64 PacketsOut = 0;
		uint32 SendTimestamp = 0;

		mutable FCriticalSection CountersLock;
		int64 SamplesEncoded = 0;
		int64 SilenceInserted = 0;
		int64 SamplesDropped = 0;
		int64 EncoderErrors = 0;
	};
}
