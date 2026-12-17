// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioPipeline.h"

#if !UE_BUILD_SHIPPING
#include "Audio/Encoders/Configs/AudioEncoderConfigAAC.h"
#endif
#include "Audio/Encoders/Configs/AudioEncoderConfigOpus.h"
#include "AVDevice.h"
#include "HAL/Event.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/RunnableThread.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "RealtimeRecorderLog.h"

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		/** Maximum queued raw audio blocks after the timeline starts before oldest blocks are dropped. */
		constexpr int32 MaxPendingBlocks = 256;
		/** A block whose capture time is further than this from its place on the timeline is resynchronised. */
		constexpr double DriftThresholdSeconds = 0.040;
		/** With no audio for this long, silence keeps the track up with the wall clock... */
		constexpr double SilenceAfterSeconds = 0.100;
		/** ...up to this far behind now, leaving room for audio that is merely late. */
		constexpr double SilenceLagSeconds = 0.060;
		/** Audio waiting for the timeline's zero beyond this is dropped from the front. */
		constexpr double MaxPendingSeconds = 2.0;
		/** libopus at 48 kHz delays its output by 2.5 ms of look-ahead plus 4 ms of delay compensation (OPUS_GET_LOOKAHEAD). */
		constexpr int32 OpusPreSkip = 312;

#if !UE_BUILD_SHIPPING
		int32 ClosestAacBitrate(int32 BitrateKbps)
		{
			// The Media Foundation AAC encoder accepts only these rates.
			static constexpr int32 Allowed[] = { 96, 128, 160, 192 };
			int32 Best = Allowed[0];
			for (const int32 Candidate : Allowed)
			{
				if (FMath::Abs(Candidate - BitrateKbps) < FMath::Abs(Best - BitrateKbps))
				{
					Best = Candidate;
				}
			}
			return Best;
		}
#endif
	}

	TSharedPtr<FAudioPipeline, ESPMode::ThreadSafe> FAudioPipeline::Create(EAudioCodec Codec, int32 BitrateKbps, FString& OutError)
	{
		TSharedPtr<FAudioPipeline, ESPMode::ThreadSafe> Pipeline = MakeShareable(new FAudioPipeline());
		FAudioStreamInfo& Info = Pipeline->StreamInfo;
		Info.SampleRate = SampleRate;
		Info.NumChannels = NumChannels;

#if UE_BUILD_SHIPPING
		if (Codec == EAudioCodec::AAC)
		{
			OutError = TEXT("AAC audio encoding is disabled in Shipping builds; request Opus or Auto instead");
			return nullptr;
		}
		if (Codec == EAudioCodec::Auto)
		{
			Codec = EAudioCodec::Opus;
		}
#else
		const bool bAutoCodec = Codec == EAudioCodec::Auto;
		const bool bAacAvailable = FAudioEncoder::IsSupported<FAudioResourceCPU, FAudioEncoderConfigAAC>();
		if (bAutoCodec)
		{
			Codec = bAacAvailable ? EAudioCodec::AAC : EAudioCodec::Opus;
		}
#endif
		auto TryOpenOpus = [&]()
		{
			Info.Codec = EAudioCodec::Opus;
			FAudioEncoderConfigOpus Config;
			Config.Samplerate = SampleRate;
			Config.NumChannels = NumChannels;
			Config.Bitrate = FMath::Clamp(BitrateKbps, 16, 510) * 1000;
			Pipeline->Encoder = FAudioEncoder::IsSupported<FAudioResourceCPU, FAudioEncoderConfigOpus>()
				? FAudioEncoder::Create<FAudioResourceCPU>(FAVDevice::GetHardwareDevice(), Config) : nullptr;
			Info.SamplesPerPacket = 960;
			Info.CodecConfiguration.Reset();
			Info.PreSkip = Private::OpusPreSkip;
			// The pre-skip goes in dOps and, as a negative first timestamp, in the edit list MP4Muxer writes; players such
			// as ffmpeg trim only by the edit list (measured: 312 samples, 6.5 ms, late without it).
			Pipeline->PrimingSamples = Private::OpusPreSkip;
		};
#if !UE_BUILD_SHIPPING
		if (Codec == EAudioCodec::AAC)
		{
			Info.Codec = EAudioCodec::AAC;
			FAudioEncoderConfigAAC Config;
			Config.Samplerate = SampleRate;
			Config.NumChannels = NumChannels;
			Config.Bitrate = Private::ClosestAacBitrate(BitrateKbps) * 1000;
			Pipeline->Encoder = bAacAvailable ? FAudioEncoder::Create<FAudioResourceCPU>(FAVDevice::GetHardwareDevice(), Config) : nullptr;
			if (Pipeline->Encoder.IsValid())
			{
				// Validate deferred transform configuration now so Auto can still fall back to Opus if AAC cannot configure.
				FAVResult ConfigResult = Pipeline->Encoder->ApplyConfig();
				if (ConfigResult.IsNotSuccess())
				{
					ConfigResult.Handle();
					Pipeline->Encoder.Reset();
				}
			}
			Info.SamplesPerPacket = 1024;
			// AudioSpecificConfig: AAC-LC (2), 48 kHz (index 3), 2 channels.
			Info.CodecConfiguration = { 0x11, 0x90 };
			if (!Pipeline->Encoder.IsValid() && bAutoCodec)
			{
				Codec = EAudioCodec::Opus;
				TryOpenOpus();
			}
		}
		else
#endif
		{
			TryOpenOpus();
		}
		if (!Pipeline->Encoder.IsValid())
		{
			OutError = FString::Printf(TEXT("no %s audio encoder could open%s"), LexToString(Codec),
				Codec == EAudioCodec::Opus ? TEXT(" (is the OpusCodecs plugin enabled?)") : TEXT(""));
			return nullptr;
		}
		Info.Backend = Pipeline->Encoder->GetBackendName();
		return Pipeline;
	}

	FAudioPipeline::~FAudioPipeline()
	{
		if (Thread != nullptr)
		{
			Thread->Kill(true);
			delete Thread;
		}
		if (WorkAvailable != nullptr)
		{
			FPlatformProcess::ReturnSynchEventToPool(WorkAvailable);
		}
	}

	bool FAudioPipeline::Start(FZeroQuery InGetZeroSeconds, FPacketHandler InPacketHandler)
	{
		GetZeroSeconds = MoveTemp(InGetZeroSeconds);
		PacketHandler = MoveTemp(InPacketHandler);
		WorkAvailable = FPlatformProcess::GetSynchEventFromPool(false);
		Thread = FRunnableThread::Create(this, TEXT("RealtimeRecorderAudio"), 0, TPri_AboveNormal);
		return Thread != nullptr;
	}

	void FAudioPipeline::StopAndFlush()
	{
		if (Thread != nullptr)
		{
			Thread->Kill(true);
			delete Thread;
			Thread = nullptr;
		}
	}

	void FAudioPipeline::Stop()
	{
		bStopRequested.store(true);
		if (WorkAvailable != nullptr)
		{
			WorkAvailable->Trigger();
		}
	}

	void FAudioPipeline::GetCounters(FRecordingCounters& InOutCounters) const
	{
		FScopeLock Lock(&CountersLock);
		InOutCounters.AudioSamplesEncoded = SamplesEncoded;
		InOutCounters.AudioSamplesSilenceInserted = SilenceInserted;
		InOutCounters.AudioSamplesDropped = SamplesDropped;
		InOutCounters.AudioEncoderErrors = EncoderErrors;
	}

	void FAudioPipeline::OnAudio(const float* Interleaved, int32 NumFrames, int32 InNumChannels, int32 InSampleRate, double FirstSampleSeconds)
	{
		if (Interleaved == nullptr || NumFrames <= 0 || InNumChannels <= 0 || InSampleRate <= 0 || bStopRequested.load())
		{
			return;
		}
		FBlock Block;
		Block.FirstSampleSeconds = FirstSampleSeconds;
		const bool bResample = InSampleRate != SampleRate;
		if (InSampleRate != LastInputRate)
		{
			LastInputRate = InSampleRate;
			ResamplePosition = 0.0;
		}
		// Downmix to stereo in the engine's channel order: quad is (FL, FR, SL, SR); 5.0 is (FL, FR, FC, SL, SR); 5.1+ is (FL, FR, FC, LFE, then L/R pairs).
		const int32 ExtraChannels = InNumChannels <= 2 ? 0 : InNumChannels <= 4 ? 1 : 1 + (InNumChannels - 3) / 2;
		const float Gain = 1.0f / (1.0f + 0.7071f * ExtraChannels);
		auto ReadFrame = [Interleaved, InNumChannels, Gain](int32 Frame, float& OutLeft, float& OutRight)
		{
			const float* const Source = Interleaved + static_cast<int64>(Frame) * InNumChannels;
			OutLeft = Source[0];
			OutRight = InNumChannels > 1 ? Source[1] : Source[0];
			if (InNumChannels == 4)
			{
				OutLeft += 0.7071f * Source[2];
				OutRight += 0.7071f * Source[3];
			}
			else if (InNumChannels == 5)
			{
				OutLeft += 0.7071f * Source[2] + 0.7071f * Source[3];
				OutRight += 0.7071f * Source[2] + 0.7071f * Source[4];
			}
			else if (InNumChannels > 2)
			{
				OutLeft += 0.7071f * Source[2];
				OutRight += 0.7071f * Source[2];
				for (int32 Channel = 4; Channel < InNumChannels; ++Channel)
				{
					((Channel % 2) == 0 ? OutLeft : OutRight) += 0.7071f * Source[Channel];
				}
			}
			OutLeft = FMath::Clamp(OutLeft * Gain, -1.0f, 1.0f);
			OutRight = FMath::Clamp(OutRight * Gain, -1.0f, 1.0f);
		};
		if (!bResample)
		{
			Block.Stereo.SetNumUninitialized(NumFrames * 2);
			for (int32 Frame = 0; Frame < NumFrames; ++Frame)
			{
				ReadFrame(Frame, Block.Stereo[Frame * 2], Block.Stereo[Frame * 2 + 1]);
			}
		}
		else
		{
			// Linear interpolation that carries its position and last frame across blocks, so block edges stay continuous.
			const double Step = static_cast<double>(InSampleRate) / SampleRate;
			Block.Stereo.Reserve(static_cast<int32>(NumFrames / Step + 2) * 2);
			while (ResamplePosition < NumFrames)
			{
				const int32 Index = FMath::FloorToInt32(ResamplePosition);
				const float Fraction = static_cast<float>(ResamplePosition - Index);
				float LeftA, RightA, LeftB, RightB;
				if (Index <= 0)
				{
					LeftA = LastInputFrame[0];
					RightA = LastInputFrame[1];
					ReadFrame(0, LeftB, RightB);
				}
				else
				{
					ReadFrame(Index - 1, LeftA, RightA);
					ReadFrame(Index, LeftB, RightB);
				}
				Block.Stereo.Add(FMath::Lerp(LeftA, LeftB, Fraction));
				Block.Stereo.Add(FMath::Lerp(RightA, RightB, Fraction));
				ResamplePosition += Step;
			}
			ResamplePosition -= NumFrames;
			ReadFrame(NumFrames - 1, LastInputFrame[0], LastInputFrame[1]);
		}
		int64 DroppedFrames = 0;
		bool bEnqueued = false;
		{
			FScopeLock Lock(&BlocksLock);
			if (!bStopRequested.load())
			{
				if (PendingBlocks.Num() >= Private::MaxPendingBlocks)
				{
					DroppedFrames = PendingBlocks[0].Stereo.Num() / 2;
					PendingBlocks.RemoveAt(0);
				}
				PendingBlocks.Add(MoveTemp(Block));
				bEnqueued = true;
			}
		}
		if (DroppedFrames > 0)
		{
			FScopeLock Lock(&CountersLock);
			SamplesDropped += DroppedFrames;
		}
		if (bEnqueued)
		{
			WorkAvailable->Trigger();
		}
	}

	uint32 FAudioPipeline::Run()
	{
#if PLATFORM_WINDOWS
		const bool bComInitialized = FPlatformMisc::CoInitialize(ECOMModel::Multithreaded);
		ON_SCOPE_EXIT
		{
			if (bComInitialized)
			{
				FPlatformMisc::CoUninitialize();
			}
		};
#endif
		TArray<FBlock> Blocks;
		for (;;)
		{
			WorkAvailable->Wait(FTimespan::FromMilliseconds(10));
			const bool bStopping = bStopRequested.load();
			const double Now = FPlatformTime::Seconds();
			if (ZeroSeconds < 0.0)
			{
				ZeroSeconds = GetZeroSeconds ? GetZeroSeconds() : -1.0;
			}
			{
				FScopeLock Lock(&BlocksLock);
				if (ZeroSeconds >= 0.0 || bStopping)
				{
					Blocks = MoveTemp(PendingBlocks);
					PendingBlocks.Reset();
				}
				else
				{
					// Until the first video frame fixes the timeline, keep only the most recent audio.
					while (!PendingBlocks.IsEmpty() && Now - PendingBlocks[0].FirstSampleSeconds > Private::MaxPendingSeconds)
					{
						PendingBlocks.RemoveAt(0);
					}
				}
			}
			if (ZeroSeconds >= 0.0)
			{
				for (FBlock& Block : Blocks)
				{
					ProcessBlock(Block);
					LastBlockArrivalSeconds = Now;
				}
				if (Now - LastBlockArrivalSeconds > Private::SilenceAfterSeconds && Now - ZeroSeconds > Private::SilenceAfterSeconds)
				{
					const int64 TargetFrames = FMath::FloorToInt64((Now - Private::SilenceLagSeconds - ZeroSeconds) * SampleRate);
					if (TargetFrames > FramesOnTimeline)
					{
						bTimelineStarted = true;
						FScopeLock Lock(&CountersLock);
						SilenceInserted += TargetFrames - FramesOnTimeline;
						Lock.Unlock();
						AppendSilence(TargetFrames - FramesOnTimeline);
					}
				}
				EncodeStaged(false);
			}
			Blocks.Reset();
			if (bStopping)
			{
				break;
			}
		}
		if (ZeroSeconds >= 0.0)
		{
			EncodeStaged(true);
		}
		if (!DebugWavPath.IsEmpty())
		{
			WriteDebugWav();
		}
		return 0;
	}

	void FAudioPipeline::ProcessBlock(FBlock& Block)
	{
		const int64 BlockFrames = Block.Stereo.Num() / 2;
		const double ExpectedSeconds = ZeroSeconds + static_cast<double>(FramesOnTimeline) / SampleRate;
		const int64 OffsetFrames = FMath::RoundToInt64((Block.FirstSampleSeconds - ExpectedSeconds) * SampleRate);
		const int64 ThresholdFrames = FMath::RoundToInt64(Private::DriftThresholdSeconds * SampleRate);
		int64 SkipFrames = 0;
		if (!bTimelineStarted)
		{
			if (OffsetFrames > 0)
			{
				bTimelineStarted = true;
				{
					FScopeLock Lock(&CountersLock);
					SilenceInserted += OffsetFrames;
				}
				AppendSilence(OffsetFrames);
			}
			else
			{
				// Audio from before the first video frame is not part of the recording.
				SkipFrames = FMath::Min(-OffsetFrames, BlockFrames);
				if (SkipFrames < BlockFrames)
				{
					bTimelineStarted = true;
				}
			}
		}
		else if (OffsetFrames > ThresholdFrames)
		{
			FScopeLock Lock(&CountersLock);
			SilenceInserted += OffsetFrames;
			Lock.Unlock();
			AppendSilence(OffsetFrames);
		}
		else if (OffsetFrames < -ThresholdFrames)
		{
			SkipFrames = FMath::Min(-OffsetFrames, BlockFrames);
			FScopeLock Lock(&CountersLock);
			SamplesDropped += SkipFrames;
		}
		if (SkipFrames < BlockFrames)
		{
			AppendSamples(Block.Stereo.GetData() + SkipFrames * 2, BlockFrames - SkipFrames);
		}
	}

	void FAudioPipeline::AppendSilence(int64 Frames)
	{
		while (Frames > 0)
		{
			const int32 Count = static_cast<int32>(FMath::Min<int64>(Frames, SampleRate));
			Staged.AddZeroed(Count * NumChannels);
			if (!DebugWavPath.IsEmpty())
			{
				DebugPcm.AddZeroed(Count * NumChannels);
			}
			FramesOnTimeline += Count;
			Frames -= Count;
			if (Frames > 0)
			{
				EncodeStaged(false);
			}
		}
	}

	void FAudioPipeline::AppendSamples(const float* Stereo, int64 Frames)
	{
		Staged.Append(Stereo, static_cast<int32>(Frames * 2));
		if (!DebugWavPath.IsEmpty())
		{
			DebugPcm.Append(Stereo, static_cast<int32>(Frames * 2));
		}
		FramesOnTimeline += Frames;
	}

	void FAudioPipeline::WriteDebugWav() const
	{
		// 32-bit float WAV (WAVE_FORMAT_IEEE_FLOAT) of the timeline as it went into the encoder.
		const uint32 DataBytes = static_cast<uint32>(DebugPcm.Num() * sizeof(float));
		TArray<uint8> Wav;
		auto Put32 = [&Wav](uint32 Value) { Wav.Append(reinterpret_cast<const uint8*>(&Value), 4); };
		auto Put16 = [&Wav](uint16 Value) { Wav.Append(reinterpret_cast<const uint8*>(&Value), 2); };
		Wav.Append(reinterpret_cast<const uint8*>("RIFF"), 4);
		Put32(36 + DataBytes);
		Wav.Append(reinterpret_cast<const uint8*>("WAVEfmt "), 8);
		Put32(16);
		Put16(3);
		Put16(NumChannels);
		Put32(SampleRate);
		Put32(SampleRate * NumChannels * sizeof(float));
		Put16(NumChannels * sizeof(float));
		Put16(32);
		Wav.Append(reinterpret_cast<const uint8*>("data"), 4);
		Put32(DataBytes);
		Wav.Append(reinterpret_cast<const uint8*>(DebugPcm.GetData()), DataBytes);
		FFileHelper::SaveArrayToFile(Wav, *DebugWavPath);
	}

	void FAudioPipeline::EncodeStaged(bool bFlush)
	{
		const int32 ChunkFrames = StreamInfo.SamplesPerPacket;
		const int32 ChunkSamples = ChunkFrames * NumChannels;
		if (bFlush)
		{
			if (PrimingSamples > 0 && (!Staged.IsEmpty() || PacketsOut > 0))
			{
				Staged.AddZeroed(PrimingSamples * NumChannels);
			}
			if (Staged.Num() % ChunkSamples != 0)
			{
				Staged.AddZeroed(ChunkSamples - Staged.Num() % ChunkSamples);
			}
		}
		int32 Consumed = 0;
		while (Staged.Num() - Consumed >= ChunkSamples)
		{
			TSharedPtr<float> Buffer(new float[ChunkSamples], [](float* Pointer) { delete[] Pointer; });
			FMemory::Memcpy(Buffer.Get(), Staged.GetData() + Consumed, ChunkSamples * sizeof(float));
			Consumed += ChunkSamples;
			const TSharedPtr<FAudioResourceCPU> Resource = MakeShared<FAudioResourceCPU>(FAVDevice::GetHardwareDevice(), Buffer,
				FAVLayout(ChunkSamples, 0, ChunkSamples), FAudioDescriptor(ChunkSamples, static_cast<float>(ChunkFrames) / SampleRate));
			FAVResult Result = Encoder->SendFrame(Resource, SendTimestamp);
			SendTimestamp += ChunkFrames * 1000 / SampleRate;
			{
				FScopeLock Lock(&CountersLock);
				if (Result.IsNotSuccess())
				{
					++EncoderErrors;
				}
				else
				{
					SamplesEncoded += ChunkFrames;
				}
			}
			if (Result.IsNotSuccess())
			{
				Result.Handle();
				UE_LOGF(LogRealtimeRecorder, Warning, "The audio encoder refused a frame: %ls", *Result.ToString());
				// The chunk's slot on the timeline passes regardless, so later packets keep their times and the track has a gap.
				++PacketsOut;
				continue;
			}
			FAudioPacket Packet;
			for (;;)
			{
				FAVResult ReceiveResult = Encoder->ReceivePacket(Packet);
				if (ReceiveResult.IsNotSuccess())
				{
					ReceiveResult.Handle();
					break;
				}
				FEncodedAudioPacket Out;
				Out.Data = TArray<uint8>(Packet.DataPtr.Get(), static_cast<int32>(Packet.DataSize));
				// Encoders emit one packet per SamplesPerPacket input frames; the decoder's output of packet N starts at
				// input frame N * SamplesPerPacket minus the encoder's priming delay.
				Out.PresentationTime = PacketsOut * ChunkFrames - PrimingSamples;
				Out.Duration = static_cast<uint32>(ChunkFrames);
				++PacketsOut;
				if (PacketHandler)
				{
					PacketHandler(MoveTemp(Out));
				}
			}
		}
		Staged.RemoveAt(0, Consumed, EAllowShrinking::No);
	}
}
