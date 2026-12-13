// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "HAL/Runnable.h"
#include "Math/IntPoint.h"
#include "Math/IntRect.h"
#include "RealtimeRecorderTypes.h"
#include "RecorderAudioProducer.h"
#include "RecorderSink.h"
#include "RecorderVideoEncoder.h"
#include "RecorderVideoProducer.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include <atomic>

#define UE_API REALTIMERECORDER_API

class FRHIGPUTextureReadback;
class FEvent;
class FPixelCaptureOutputFrameRHI;
class FRunnableThread;
class IPixelCaptureOutputFrame;

namespace UE::RealtimeRecorder
{
	class FAudioPipeline;

	/** Configuration settings passed to FRealtimeRecording::Create. */
	struct FRecordingSettings
	{
		/** Frames per second, 1 to 120. With ETimingMode::Provided it is only the nominal rate of the last frame. */
		int32 FrameRate = 30;
		/** Target video bitrate in kbps. */
		int32 VideoBitrateKbps = 12000;
		/** Video codec to encode with. */
		EVideoCodec VideoCodec = EVideoCodec::H264;
		/** Whether frames are paced by wall clock or stamped with producer-provided sample times. */
		ETimingMode TimingMode = ETimingMode::WallClock;
		/** Seconds to wait for a hardware copy slot or CPU readback and encode-queue space with ETimingMode::Provided; 0 drops without waiting. After a timeout, fail fast until a slot is available again. */
		double PushWaitTimeoutSeconds = 0.0;
		/** Fixed video size, rounded down to even dimensions. Zero uses the initial producer size. Aspect changes add black bars. */
		FIntPoint EncodeSize = FIntPoint::ZeroValue;
		/** Frames drawn before this engine frame (GFrameCounter) are not recorded; 0 records from the start. */
		uint64 FirstEngineFrame = 0;
		/** Frames delivered before recording starts, letting the encoder and producer settle; they are not written. */
		int32 WarmupFrames = 0;
		/** Seconds to record after warm-up; 0 = until stopped. */
		double MaxDurationSeconds = 0.0;
		/** Audio codec used when an audio producer is given. Audio needs ETimingMode::WallClock. */
		EAudioCodec AudioCodec = EAudioCodec::Auto;
		/** Target audio bitrate in kbps. */
		int32 AudioBitrateKbps = 160;
		/** Stops the recording with EStopReason::DiskSpace when the output volume's free space falls below this; 0 = never. */
		uint64 MinFreeDiskBytes = 0;
		/** Maximum frame index entries to retain. Zero disables the index. Video continues if the index overflows. */
		int32 MaxFrameRecords = 1 << 20;
#if WITH_DEV_AUTOMATION_TESTS
		/** Session-local stall injection per encoded frame. */
		TSharedPtr<std::atomic<int32>> TestEncodeDelayMs;
		/** Elapsed join time at the last decision to keep waiting for the encoder. */
		TSharedPtr<std::atomic<double>> TestEncodeJoinWaitSeconds;
#endif
	};

	/**
	 * One recording: a producer's frames -> crop and scale to the encode size -> readback or GPU copy -> encoder -> sinks.
	 *
	 * Create, Stop and Discard are called on the game thread. The recording owns an encode thread; frames are copied on
	 * the render thread and handed over when their GPU copy has completed.
	 */
	class FRealtimeRecording : public TSharedFromThis<FRealtimeRecording, ESPMode::ThreadSafe>, public FRunnable
	{
	public:
		using FOnFinished = TFunction<void(const FRecordingResult&)>;

		/**
		 * Opens the encoder, begins the sinks and starts the producer. Returns null with
		 * OutError if any of that fails; OutError starts with "[Unavailable]" when no encoder could open.
		 */
		[[nodiscard]] static UE_API TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Create(
			const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
			TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
			const FRecordingSettings& Settings,
			FString& OutError);

		/**
		 * As above, with audio from AudioProducer (null for video only), encoded with Settings.AudioCodec. OutEncoderFailure, if
		 * given, says why the video encoder did not open (None when it did, or when something else failed).
		 */
		[[nodiscard]] static UE_API TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Create(
			const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
			const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe>& AudioProducer,
			TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
			const FRecordingSettings& Settings,
			FString& OutError,
			EVideoEncoderOpenFailure* OutEncoderFailure = nullptr);

		/** Stops any active audio/encode threads before tearing down members. */
		UE_API virtual ~FRealtimeRecording() override;

		/**
		 * Stops capturing and finalizes the sinks on a background thread. OnFinished runs on the game thread once the
		 * output is final. Calling it again, or after the recording stopped itself, only adds OnFinished.
		 */
		UE_API void Stop(EStopReason Reason, FOnFinished OnFinished = nullptr);

		/**
		 * Waits up to 30 s from the start of finalization. On timeout the snapshot is Finalizing with an error.
		 * Leave the output alone until AddOnFinalized delivers the terminal result on the game thread.
		 */
		UE_API FRecordingResult StopAndWait(EStopReason Reason);

		/** Stops an active or finalizing recording and deletes its output. Once already terminal, only runs OnFinished with the existing result. */
		UE_API void Discard(FOnFinished OnFinished = nullptr);

		/** Requests discard and waits with the same timeout and Finalizing semantics as StopAndWait. */
		UE_API FRecordingResult DiscardAndWait();

		/** Returns a thread-safe snapshot of the recording's current state and counters. */
		UE_API FRecordingProgress GetProgress() const;

		/** Returns the recording's current lifecycle state. */
		UE_API ERecordingState GetState() const;

		/** Complete frame index in order, or empty if disabled or MaxFrameRecords was exceeded. */
		UE_API TArray<FFrameRecord> GetFrameRecords() const;

		/** Actual encoder codec, including a forced CPU override. */
		EVideoCodec GetVideoCodec() const { return VideoCodec; }

		/** Returns the immutable settings this recording was created with. */
		const FRecordingSettings& GetSettings() const { return Settings; }

		/** Returns the primary output path reported by the recording's sinks, or empty if none. */
		UE_API FString GetOutputPath() const;

		/** Adds a callback that fires on the game thread once the output is final, however the recording was stopped. */
		UE_API void AddOnFinalized(FOnFinished Callback);

	private:
		class FFrameReceiver;

		struct FRhiCopySlot
		{
			FGPUFenceRHIRef Fence;
			TSharedPtr<FPixelCaptureOutputFrameRHI> OutputFrame;
		};

		struct FQueuedFrame
		{
			TSharedPtr<IPixelCaptureOutputFrame> Frame;
			TSharedPtr<FRhiCopySlot> RhiSlot;
			double SubmitSeconds = 0.0;
			FFrameRecord Record;
		};

		FRealtimeRecording(const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& InProducer, TArray<TSharedRef<ISink, ESPMode::ThreadSafe>>&& InSinks,
			const FRecordingSettings& InSettings);

		bool Begin(FString& OutError, EVideoEncoderOpenFailure* OutEncoderFailure);

		// FRunnable
		virtual uint32 Run() override;
		virtual void Stop() override;

		EPushFrameResult OnSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing, double* OutWaitedSeconds = nullptr);
		bool IsFrameDue_RenderThread(double NowSeconds);
		void PumpCpuReadbacks_RenderThread();
		EPushFrameResult ReserveCpuReadback_RenderThread(double* OutWaitedSeconds);
		void DeliverVideoPackets();
		void ProcessFrame(FQueuedFrame& Frame);
		bool Tick(float DeltaTime);
		void BeginStop(EStopReason Reason, bool bKeepOutput, FOnFinished OnFinished);
		FRecordingResult SnapshotResultLocked() const;
		FRecordingResult WaitForResult();
		void DrainAndFinish_RenderThread(double Deadline);
		void FinishOnBackgroundThread();
		/** Stops the encode thread and waits for it up to a timeout; false (thread left running) when it does not return. */
		bool JoinEncodeThread();
		/** Frees an abandoned recording, on a task, once its encode thread has returned; called by that thread alone. */
		void ReleaseAbandoned();
		void AddWarning(const FString& Warning);

		TSharedRef<IVideoProducer, ESPMode::ThreadSafe> Producer;
		TSharedPtr<IAudioProducer, ESPMode::ThreadSafe> AudioProducer;
		TSharedPtr<FAudioPipeline, ESPMode::ThreadSafe> AudioPipeline;
		FString AudioBackend;
		/** The timeline's zero: the first recorded frame's capture time, or negative until it is known. */
		std::atomic<double> TimelineZeroSeconds{ -1.0 };
		TArray<FEncodedAudioPacket> AudioQueue;
		TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks;
		FRecordingSettings Settings;
		TSharedPtr<FFrameReceiver, ESPMode::ThreadSafe> Receiver;
		TSharedPtr<IVideoEncoder, ESPMode::ThreadSafe> Encoder;
		FIntPoint EncodeSize = FIntPoint::ZeroValue;
		FString VideoBackend;
		EVideoCodec VideoCodec = EVideoCodec::H264;
		FTSTicker::FDelegateHandle TickerHandle;
		std::atomic<double> StartSeconds{ -1.0 };
		double NextDiskCheckSeconds = 0.0;

		bool bUseRhiCopyPool = false;

		// Each in-flight staging copy reserves one encode queue entry, including during stop.
		struct FCpuReadback
		{
			TUniquePtr<FRHIGPUTextureReadback> Copy;
			FFrameRecord Record;
		};
		static constexpr int32 NumCpuSlots = 3;
		FCpuReadback CpuSlots[NumCpuSlots];
		int32 CpuHead = 0;
		int32 CpuPending = 0;

		// Render thread.
		double NextFrameDueSeconds = 0.0;
		int32 FramesSeenForWarmup = 0;
		double FirstSampleSeconds = 0.0;
		double LastSampleSeconds = 0.0;
		bool bHasSampleTime = false;
		FIntPoint LastRegionSize = FIntPoint::ZeroValue;
		int32 NextFrameIndex = 0;
		bool bPushWaitRanOut = false;
		std::atomic<bool> bAudioQueueOverflow{ false };

		std::atomic<bool> bAcceptingFrames{ false };

		// The render thread hands frames to the encode thread through this queue.
		FCriticalSection QueueLock;
		TArray<FQueuedFrame> EncodeQueue;
		TArray<TSharedPtr<FRhiCopySlot>> FreeRhiSlots;
		int32 RhiSlotsAllocated = 0;
		FEvent* WorkAvailable = nullptr;
		FEvent* QueueSpaceAvailable = nullptr;
		FRunnableThread* EncodeThread = nullptr;
		std::atomic<bool> bStopRequested{ false };
		std::atomic<bool> bKeepOutputOnFinish{ true };
		/**
		 * Who owns the encoder once the encode thread is done: Run moves Running to Exited as it returns (the stop then joins it and
		 * tears the encoder down); a stop that gives up moves Running to Abandoned (Run then tears it down and frees the recording).
		 */
		enum class EEncodeThreadHandOff : int32
		{
			Running,
			Exited,
			Abandoned,
		};
		std::atomic<int32> EncodeThreadHandOff{ static_cast<int32>(EEncodeThreadHandOff::Running) };
		/** Held around every sink write on the encode thread and pixel-sink record queries; once bSinksClosed is set, a late encode thread writes nothing. */
		mutable FCriticalSection SinkLock;
		bool bSinksClosed = false;
		/**
		 * Set when the encode thread did not return in time (a driver call that never completes): the thread, the encoder
		 * and this recording are then left alive rather than freed under it.
		 */
		TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> AbandonedSelf;
		FRunnableThread* AbandonedThread = nullptr;

		// Encode thread, then the finishing thread.
		TArray<FEncodedVideoPacket> PacketScratch;
		int64 LastWrittenPresentationTime = -1;
		int32 ConsecutiveEncoderErrors = 0;
		FString EncoderFlushError;

		mutable FCriticalSection StateLock;
		ERecordingState State = ERecordingState::Opening;
		EStopReason StopReason = EStopReason::None;
		FRecordingCounters Counters;
		FString LastEncoderError;
		bool bFatalEncoderError = false;
		TArray<FString> Warnings;
		TArray<FFrameRecord> FrameRecords;
		int64 LastPresentationTime = 0;
		uint32 LastFrameDuration = 0;
		double DurationSeconds = 0.0;
		FString Error;
		TArray<FOnFinished> FinishedCallbacks;
		FRecordingResult Result;
		std::atomic<bool> bStopping{ false };
		/** When BeginStop first ran; the bounded wait counts from here. */
		double StopBeganSeconds = 0.0;
	};
}

#undef UE_API
