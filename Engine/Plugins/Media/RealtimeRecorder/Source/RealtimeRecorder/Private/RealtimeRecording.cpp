// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RealtimeRecording.h"

#include "Async/Async.h"
#include "AudioPipeline.h"
#include "GlobalShader.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/RunnableThread.h"
#include "MediaShaders.h"
#include "HAL/PlatformMisc.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "PixelCaptureCapturerRHIToI420CPU.h"
#include "PixelCaptureInputFrameRHI.h"
#include "PixelCaptureOutputFrameRHI.h"
#include "PixelFormat.h"
#include "RealtimeRecorderLog.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "ScreenPass.h"
#include "Tasks/Task.h"
#include "UnrealClient.h"

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		constexpr int32 MaxQueuedFrames = 8;
		constexpr double CaptureDrainTimeoutSeconds = 2.0;
		/** A healthy encoder drains its queue (at most MaxQueuedFrames per capturer) well within this. */
		constexpr double EncodeThreadJoinTimeoutSeconds = 5.0;
		/** Above the drain (2 s), encode-thread join (5 s), muxer finish (10 s) and encoder teardown (3 s) together, so only a stop that is itself stuck hits it. */
		constexpr double StopWaitTimeoutSeconds = 30.0;
		/** How long a finish waits for the encoder's teardown before delivering the result without it. */
		constexpr double EncoderTeardownWaitSeconds = 3.0;
		constexpr double FenceTimeoutSeconds = 1.0;
		constexpr double DiskCheckIntervalSeconds = 1.0;

		TAutoConsoleVariable<int32> CVarDumpAudioWav(
			TEXT("RealtimeRecorder.Debug.DumpAudioWav"),
			0,
			TEXT("1 also writes each recording's audio timeline, before encoding, to <output>.timeline.wav, to measure codec delay."));

		TAutoConsoleVariable<int32> CVarEncodeStallMs(
			TEXT("RealtimeRecorder.Debug.EncodeStallMs"),
			0,
			TEXT("Holds the encode thread this many milliseconds before each frame, as a driver call that does not return would, to test that stopping stays bounded."));

		class FFrameUserData : public FPixelCaptureUserData
		{
		public:
			FFrameRecord Record;
			double SubmitSeconds = 0.0;
		};

		void FlushD3D11PendingFences(FRHICommandListImmediate& RHICmdList)
		{
			// D3D11 fences only signal once the driver queue is flushed; waiting on a trailing fence flushes it.
			// Unbounded, like PlayCheck's previous encoder. Remove with D3D11.
			if (const FGPUFenceRHIRef Fence = RHICreateGPUFence(TEXT("RealtimeRecorderD3D11FenceFlush")))
			{
				RHICmdList.WriteGPUFence(Fence);
				Fence->Wait(RHICmdList, FRHIGPUMask::All());
			}
		}

		FTextureRHIRef CreateRhiCopyTexture(FRHICommandListImmediate& RHICmdList, FIntPoint EncodeSize)
		{
			FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(TEXT("RealtimeRecorderRhiCopy"), EncodeSize.X, EncodeSize.Y, PF_B8G8R8A8);
			const ERHIInterfaceType RhiType = RHIGetInterfaceType();
			if (RhiType == ERHIInterfaceType::Metal)
			{
				TextureDesc.SetClearValue(FClearValueBinding::None)
					.SetFlags(ETextureCreateFlags::CPUReadback)
					.SetInitialState(ERHIAccess::CPURead);
			}
			else if (RhiType == ERHIInterfaceType::D3D11 || RhiType == ERHIInterfaceType::D3D12 || RhiType == ERHIInterfaceType::Vulkan)
			{
				const ETextureCreateFlags CopyFlags = (RhiType == ERHIInterfaceType::D3D11 || RhiType == ERHIInterfaceType::D3D12)
					? (ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
					: ETextureCreateFlags::RenderTargetable;
				TextureDesc.SetClearValue(FClearValueBinding::None)
					.SetFlags(CopyFlags)
					.SetInitialState(ERHIAccess::Present);
			}
			TextureDesc.DetermineInititialState();
			if (RhiType == ERHIInterfaceType::Vulkan)
			{
				TextureDesc.AddFlags(ETextureCreateFlags::External);
			}
			else if (RhiType == ERHIInterfaceType::D3D11 || RhiType == ERHIInterfaceType::D3D12)
			{
				TextureDesc.AddFlags(ETextureCreateFlags::Shared);
			}
			return RHICmdList.CreateTexture(TextureDesc);
		}
	}

	class FRealtimeRecording::FFrameReceiver : public IVideoFrameReceiver
	{
	public:
		explicit FFrameReceiver(const TWeakPtr<FRealtimeRecording, ESPMode::ThreadSafe>& InRecording)
			: Recording(InRecording)
		{
		}

		virtual void OnSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing) override
		{
			if (TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Pinned = Recording.Pin())
			{
				Pinned->OnSourceFrame_RenderThread(Source, Region, Timing);
			}
		}

		virtual EPushFrameResult PushSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing, double* OutWaitedSeconds) override
		{
			if (TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Pinned = Recording.Pin())
			{
				return Pinned->OnSourceFrame_RenderThread(Source, Region, Timing, OutWaitedSeconds);
			}
			if (OutWaitedSeconds != nullptr)
			{
				*OutWaitedSeconds = 0.0;
			}
			return EPushFrameResult::NotAccepting;
		}

	private:
		TWeakPtr<FRealtimeRecording, ESPMode::ThreadSafe> Recording;
	};

	TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> FRealtimeRecording::Create(
		const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
		TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
		const FRecordingSettings& Settings,
		FString& OutError)
	{
		return Create(Producer, nullptr, MoveTemp(Sinks), Settings, OutError);
	}

	TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> FRealtimeRecording::Create(
		const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
		const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe>& AudioProducer,
		TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
		const FRecordingSettings& Settings,
		FString& OutError,
		EVideoEncoderOpenFailure* OutEncoderFailure)
	{
		check(IsInGameThread());
		if (OutEncoderFailure != nullptr)
		{
			*OutEncoderFailure = EVideoEncoderOpenFailure::None;
		}
		if (AudioProducer.IsValid() && Settings.TimingMode != ETimingMode::WallClock)
		{
			OutError = TEXT("[BadRequest] audio is recorded on the wall clock, so it needs ETimingMode::WallClock");
			return nullptr;
		}
		if (Settings.FrameRate < 1 || Settings.FrameRate > 120)
		{
			OutError = FString::Printf(TEXT("[BadRequest] FrameRate %d is outside 1 to 120"), Settings.FrameRate);
			return nullptr;
		}
		if (!FMath::IsFinite(Settings.MaxDurationSeconds) || Settings.MaxDurationSeconds < 0.0)
		{
			OutError = TEXT("[BadRequest] MaxDurationSeconds must be finite and nonnegative");
			return nullptr;
		}
		if (!FMath::IsFinite(Settings.PushWaitTimeoutSeconds) || Settings.PushWaitTimeoutSeconds < 0.0)
		{
			OutError = FString::Printf(TEXT("[BadRequest] PushWaitTimeoutSeconds %.3f must be finite and nonnegative"), Settings.PushWaitTimeoutSeconds);
			return nullptr;
		}
		if (Settings.PushWaitTimeoutSeconds > 0.0 && Settings.TimingMode != ETimingMode::Provided)
		{
			OutError = TEXT("[BadRequest] PushWaitTimeoutSeconds requires ETimingMode::Provided");
			return nullptr;
		}
		if (Sinks.IsEmpty())
		{
			OutError = TEXT("[BadRequest] a recording needs at least one sink");
			return nullptr;
		}
		TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Recording = MakeShareable(new FRealtimeRecording(Producer, MoveTemp(Sinks), Settings));
		Recording->AudioProducer = AudioProducer;
		if (!Recording->Begin(OutError, OutEncoderFailure))
		{
			return nullptr;
		}
		return Recording;
	}

	FRealtimeRecording::FRealtimeRecording(const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& InProducer,
		TArray<TSharedRef<ISink, ESPMode::ThreadSafe>>&& InSinks, const FRecordingSettings& InSettings)
		: Producer(InProducer)
		, Sinks(MoveTemp(InSinks))
		, Settings(InSettings)
	{
	}

	FRealtimeRecording::~FRealtimeRecording()
	{
		if (TickerHandle.IsValid())
		{
			FTSTicker::RemoveTicker(TickerHandle);
		}
		if (AudioProducer.IsValid())
		{
			if (IsInGameThread())
			{
				AudioProducer->Stop();
			}
			else
			{
				AsyncTask(ENamedThreads::GameThread, [Source = MoveTemp(AudioProducer)]() { Source->Stop(); });
			}
		}
		if (AudioPipeline.IsValid())
		{
			AudioPipeline->StopAndFlush();
		}
		if (EncodeThread != nullptr)
		{
			EncodeThread->Kill(true);
			delete EncodeThread;
		}
		if (AbandonedThread != nullptr)
		{
			// Only reached once its Run has returned (ReleaseAbandoned), so this waits for the thread's last instructions.
			AbandonedThread->Kill(true);
			delete AbandonedThread;
		}
		if (WorkAvailable != nullptr)
		{
			FPlatformProcess::ReturnSynchEventToPool(WorkAvailable);
		}
		if (QueueSpaceAvailable != nullptr)
		{
			FPlatformProcess::ReturnSynchEventToPool(QueueSpaceAvailable);
		}
	}

	bool FRealtimeRecording::Begin(FString& OutError, EVideoEncoderOpenFailure* OutEncoderFailure)
	{
		const FIntPoint RequestedSize = Settings.EncodeSize.X > 0 && Settings.EncodeSize.Y > 0 ? Settings.EncodeSize : Producer->GetSourceSize();
		EncodeSize = FIntPoint(RequestedSize.X & ~1, RequestedSize.Y & ~1);
		if (EncodeSize.X < 2 || EncodeSize.Y < 2)
		{
			OutError = FString::Printf(TEXT("[NotFound] %s has no visible size (%dx%d)"), *Producer->GetDescription(), RequestedSize.X, RequestedSize.Y);
			return false;
		}

		FVideoEncoderSettings EncoderSettings;
		EncoderSettings.Codec = Settings.VideoCodec;
		EncoderSettings.Size = EncodeSize;
		EncoderSettings.FrameRate = Settings.FrameRate;
		EncoderSettings.BitrateKbps = Settings.VideoBitrateKbps;
		// Sinks force keyframes where they need them; this is the longest gap the encoder may leave.
		EncoderSettings.KeyframeInterval = Settings.FrameRate * 4;
		FString EncoderError;
		Encoder = CreateVideoEncoder(EncoderSettings, EncoderError, OutEncoderFailure);
		if (!Encoder.IsValid())
		{
			++Counters.FailedEncoderOpens;
			OutError = FString::Printf(TEXT("[Unavailable] %s"), *EncoderError);
			return false;
		}
		VideoBackend = Encoder->GetBackendName();

		const bool bWantsAudio = AudioProducer.IsValid() && Sinks.ContainsByPredicate([](const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink) { return Sink->WantsEncodedAudio(); });
		if (bWantsAudio)
		{
			FString AudioError;
			AudioPipeline = FAudioPipeline::Create(Settings.AudioCodec, Settings.AudioBitrateKbps, AudioError);
			if (!AudioPipeline.IsValid())
			{
				++Counters.FailedEncoderOpens;
				OutError = FString::Printf(TEXT("[Unavailable] %s"), *AudioError);
				return false;
			}
			AudioBackend = AudioPipeline->GetStreamInfo().Backend;
			if (Private::CVarDumpAudioWav.GetValueOnGameThread() != 0)
			{
				AudioPipeline->SetDebugWavPath(GetOutputPath() + TEXT(".timeline.wav"));
			}
		}

		bUseRhiCopyPool = Encoder->GetInput() == EEncoderInput::RHITexture;
		if (!bUseRhiCopyPool)
		{
			if (Settings.PushWaitTimeoutSeconds > 0.0)
			{
				OutError = TEXT("[BadRequest] PushWaitTimeoutSeconds requires an RHI video encoder");
				return false;
			}
			FPixelCaptureCapturerConfig CapturerConfig;
			CapturerConfig.OutputResolution = EncodeSize;
			CpuCapturer = FPixelCaptureCapturerRHIToI420CPU::Create(CapturerConfig);
			CpuCapturer->OnComplete.AddSP(this, &FRealtimeRecording::OnCaptureComplete);
		}

		FVideoStreamInfo VideoInfo;
		VideoInfo.Codec = Encoder->GetCodec();
		VideoInfo.Size = EncodeSize;
		VideoInfo.FrameRate = Settings.FrameRate;
		VideoInfo.Backend = VideoBackend;
		int32 NumSinksToRollback = 0;
		ON_SCOPE_EXIT
		{
			for (int32 Index = 0; Index < NumSinksToRollback; ++Index)
			{
				FString Ignored;
				Sinks[Index]->Finish(false, Ignored);
			}
		};
		for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
		{
			FString SinkError;
			if (!Sink->Begin(VideoInfo, SinkError))
			{
				OutError = FString::Printf(TEXT("[BadRequest] %s: %s"), *Sink->GetDescription(), *SinkError);
				return false;
			}
			++NumSinksToRollback;
			if (AudioPipeline.IsValid() && Sink->WantsEncodedAudio() && !Sink->BeginAudio(AudioPipeline->GetStreamInfo(), SinkError))
			{
				OutError = FString::Printf(TEXT("[BadRequest] %s: %s"), *Sink->GetDescription(), *SinkError);
				return false;
			}
		}

		WorkAvailable = FPlatformProcess::GetSynchEventFromPool(false);
		QueueSpaceAvailable = FPlatformProcess::GetSynchEventFromPool(false);
		EncodeThread = FRunnableThread::Create(this, TEXT("RealtimeRecorderEncode"), 0, TPri_AboveNormal);
		if (EncodeThread == nullptr)
		{
			OutError = TEXT("[Unavailable] could not start the encode thread");
			return false;
		}

		if (AudioPipeline.IsValid())
		{
			constexpr int32 MaxQueuedAudioPackets = 2048;
			// ~FRealtimeRecording stops and joins AudioPipeline before destroying any member, so `this` outlives
			// the audio thread and the audio thread can never drop the last reference to FRealtimeRecording.
			const bool bAudioStarted = AudioPipeline->Start(
				[this]()
				{
					return TimelineZeroSeconds.load();
				},
				[this, MaxQueuedAudioPackets](FEncodedAudioPacket&& Packet)
				{
					{
						FScopeLock Lock(&QueueLock);
						if (AudioQueue.Num() < MaxQueuedAudioPackets)
						{
							AudioQueue.Add(MoveTemp(Packet));
						}
						else
						{
							bAudioQueueOverflow.store(true);
						}
					}
					WorkAvailable->Trigger();
				});
			if (!bAudioStarted)
			{
				OutError = TEXT("[Unavailable] could not start the audio thread");
				EncodeThread->Kill(true);
				delete EncodeThread;
				EncodeThread = nullptr;
				return false;
			}
			FString AudioProducerError;
			if (!AudioProducer->Start(AudioPipeline.ToSharedRef(), AudioProducerError))
			{
				AddWarning(FString::Printf(TEXT("%s did not start (%s); the audio track will be silent"), *AudioProducer->GetDescription(), *AudioProducerError));
			}
		}

		Receiver = MakeShared<FFrameReceiver, ESPMode::ThreadSafe>(AsWeak());
		bAcceptingFrames.store(true);
		FString ProducerError;
		if (!Producer->Start(Receiver.ToSharedRef(), ProducerError))
		{
			bAcceptingFrames.store(false);
			OutError = FString::Printf(TEXT("[NotFound] %s"), *ProducerError);
			if (AudioPipeline.IsValid())
			{
				AudioProducer->Stop();
				AudioProducer.Reset();
				AudioPipeline->StopAndFlush();
			}
			EncodeThread->Kill(true);
			delete EncodeThread;
			EncodeThread = nullptr;
			return false;
		}

		NumSinksToRollback = 0;
		if (Settings.WarmupFrames <= 0)
		{
			StartSeconds.store(FPlatformTime::Seconds());
		}
		TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateThreadSafeSP(this, &FRealtimeRecording::Tick));
		{
			FScopeLock Lock(&StateLock);
			State = ERecordingState::Recording;
		}
		UE_LOGF(LogRealtimeRecorder, Log, "Recording %ls at %dx%d, %d fps, %ls, encoder %ls, into %d sink(s)", *Producer->GetDescription(), EncodeSize.X, EncodeSize.Y,
			Settings.FrameRate, LexToString(Settings.VideoCodec), *VideoBackend, Sinks.Num());
		return true;
	}

	FString FRealtimeRecording::GetOutputPath() const
	{
		for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
		{
			const FString Path = Sink->GetOutputPath();
			if (!Path.IsEmpty())
			{
				return Path;
			}
		}
		return FString();
	}

	ERecordingState FRealtimeRecording::GetState() const
	{
		FScopeLock Lock(&StateLock);
		return State;
	}

	FRecordingProgress FRealtimeRecording::GetProgress() const
	{
		FScopeLock Lock(&StateLock);
		FRecordingProgress Progress;
		Progress.State = State;
		Progress.StopReason = StopReason;
		Progress.Counters = Counters;
		if (AudioPipeline.IsValid())
		{
			AudioPipeline->GetCounters(Progress.Counters);
		}
		Progress.EncodeSize = EncodeSize;
		Progress.VideoBackend = VideoBackend;
		Progress.AudioBackend = AudioBackend;
		Progress.DurationSeconds = DurationSeconds;
		Progress.Warnings = Warnings;
		return Progress;
	}

	TArray<FFrameRecord> FRealtimeRecording::GetFrameRecords() const
	{
		FScopeLock Lock(&StateLock);
		return FrameRecords;
	}

	void FRealtimeRecording::AddWarning(const FString& Warning)
	{
		UE_LOGF(LogRealtimeRecorder, Warning, "%ls", *Warning);
		FScopeLock Lock(&StateLock);
		Warnings.AddUnique(Warning);
	}

	bool FRealtimeRecording::Tick(float /*DeltaTime*/)
	{
		if (GetState() != ERecordingState::Recording)
		{
			return true;
		}
		EStopReason Reason = EStopReason::None;
		if (bAudioQueueOverflow.load())
		{
			Reason = EStopReason::Error;
		}
		else if (!Producer->IsSourceAlive())
		{
			Reason = EStopReason::ViewportClosed;
		}
		else if (const double Start = StartSeconds.load(); Start >= 0.0 && Settings.MaxDurationSeconds > 0.0 && FPlatformTime::Seconds() - Start >= Settings.MaxDurationSeconds)
		{
			Reason = EStopReason::DurationLimit;
		}
		else if (Settings.MinFreeDiskBytes > 0 && FPlatformTime::Seconds() >= NextDiskCheckSeconds)
		{
			NextDiskCheckSeconds = FPlatformTime::Seconds() + Private::DiskCheckIntervalSeconds;
			uint64 TotalBytes = 0;
			uint64 FreeBytes = 0;
			const FString Directory = FPaths::GetPath(GetOutputPath());
			if (!Directory.IsEmpty() && FPlatformMisc::GetDiskTotalAndFreeSpace(Directory, TotalBytes, FreeBytes) && FreeBytes < Settings.MinFreeDiskBytes)
			{
				AddWarning(FString::Printf(TEXT("Free disk space fell to %llu MB, below the %llu MB floor; the recording stopped."),
					FreeBytes / (1024 * 1024), Settings.MinFreeDiskBytes / (1024 * 1024)));
				Reason = EStopReason::DiskSpace;
			}
		}
		if (Reason == EStopReason::None)
		{
			bool bEncoderFailed = false;
			FString EncoderErrorSnapshot;
			{
				FScopeLock Lock(&StateLock);
				bEncoderFailed = bFatalEncoderError;
				if (bEncoderFailed)
				{
					EncoderErrorSnapshot = LastEncoderError;
				}
			}
			if (bEncoderFailed)
			{
				AddWarning(FString::Printf(TEXT("Video encoder failed repeatedly (%s); the recording stopped."), *EncoderErrorSnapshot));
				Reason = EStopReason::Error;
			}
		}
		if (Reason == EStopReason::None)
		{
			for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
			{
				FString SinkError;
				if (Sink->HasFailed(SinkError))
				{
					AddWarning(FString::Printf(TEXT("%s failed while recording (%s); the recording stopped."), *Sink->GetDescription(), *SinkError));
					Reason = EStopReason::Error;
					break;
				}
			}
		}
		if (Reason != EStopReason::None)
		{
			Stop(Reason);
		}
		return true;
	}

	bool FRealtimeRecording::IsFrameDue_RenderThread(double NowSeconds)
	{
		const double Interval = 1.0 / Settings.FrameRate;
		if (NextFrameDueSeconds == 0.0)
		{
			NextFrameDueSeconds = NowSeconds + Interval;
			return true;
		}
		// A quarter interval of slack keeps a source running at exactly the frame rate from skipping frames on jitter.
		if (NowSeconds + 0.25 * Interval < NextFrameDueSeconds)
		{
			return false;
		}
		NextFrameDueSeconds += Interval;
		if (NextFrameDueSeconds < NowSeconds)
		{
			// After a hitch, restart the grid instead of catching up with frames only a few milliseconds apart.
			const int64 Missed = static_cast<int64>((NowSeconds - NextFrameDueSeconds) / Interval) + 1;
			FScopeLock Lock(&StateLock);
			Counters.LateSlots += Missed;
			NextFrameDueSeconds = NowSeconds + Interval;
		}
		return true;
	}

	EPushFrameResult FRealtimeRecording::OnSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const FFrameTiming& Timing, double* OutWaitedSeconds)
	{
		check(IsInRenderingThread());
		if (OutWaitedSeconds != nullptr)
		{
			*OutWaitedSeconds = 0.0;
		}
		if (!bAcceptingFrames.load() || Source == nullptr)
		{
			return EPushFrameResult::NotAccepting;
		}
		{
			FScopeLock Lock(&StateLock);
			++Counters.SourceFrames;
		}
		if (Timing.EngineFrame < Settings.FirstEngineFrame)
		{
			return EPushFrameResult::Skipped;
		}
		if (Source->GetDesc().NumSamples > 1)
		{
			AddWarning(TEXT("Skipping multisampled source texture; RealtimeRecorder requires a resolved single-sample 2D texture."));
			return EPushFrameResult::Skipped;
		}
		const FIntPoint RegionSize(Region.Width() & ~1, Region.Height() & ~1);
		if (RegionSize.X < 2 || RegionSize.Y < 2)
		{
			return EPushFrameResult::Skipped;
		}

		if (FramesSeenForWarmup < Settings.WarmupFrames)
		{
			if (++FramesSeenForWarmup == Settings.WarmupFrames)
			{
				StartSeconds.store(FPlatformTime::Seconds());
			}
			return EPushFrameResult::Skipped;
		}
		if (Settings.TimingMode == ETimingMode::WallClock)
		{
			if (!IsFrameDue_RenderThread(Timing.CaptureSeconds))
			{
				return EPushFrameResult::Skipped;
			}
		}
		else if (bHasSampleTime && Timing.SampleSeconds <= LastSampleSeconds)
		{
			AddWarning(FString::Printf(TEXT("A provided sample time did not increase (%.6f after %.6f); the frame was skipped"), Timing.SampleSeconds, LastSampleSeconds));
			return EPushFrameResult::Skipped;
		}

		TSharedPtr<FRhiCopySlot> RhiSlot;
		if (bUseRhiCopyPool)
		{
			auto TryAcquireSlot = [this]() -> TSharedPtr<FRhiCopySlot>
			{
				FScopeLock Lock(&QueueLock);
				if (!FreeRhiSlots.IsEmpty())
				{
					TSharedPtr<FRhiCopySlot> Slot = MoveTemp(FreeRhiSlots[0]);
					FreeRhiSlots.RemoveAt(0);
					return Slot;
				}
				if (RhiSlotsAllocated < Private::MaxQueuedFrames)
				{
					++RhiSlotsAllocated;
					return MakeShared<FRhiCopySlot>();
				}
				return nullptr;
			};

			RhiSlot = TryAcquireSlot();
			if (!RhiSlot.IsValid() && Settings.PushWaitTimeoutSeconds > 0.0)
			{
				const double WaitStart = FPlatformTime::Seconds();
				double WaitedSeconds = 0.0;
				bool bFlushedD3D11Fences = false;
				while (!bStopping.load() && !bPushWaitRanOut && !RhiSlot.IsValid() && WaitedSeconds < Settings.PushWaitTimeoutSeconds)
				{
					if (RHIGetInterfaceType() == ERHIInterfaceType::D3D11 && !bFlushedD3D11Fences)
					{
						Private::FlushD3D11PendingFences(FRHICommandListImmediate::Get());
						bFlushedD3D11Fences = true;
					}
					// Note: assumes the encode thread does not block on the render thread once the session is open.
					const uint32 RemainingMs = static_cast<uint32>(FMath::Clamp((Settings.PushWaitTimeoutSeconds - WaitedSeconds) * 1000.0, 1.0, 20.0));
					QueueSpaceAvailable->Wait(RemainingMs);
					WaitedSeconds = FPlatformTime::Seconds() - WaitStart;
					RhiSlot = TryAcquireSlot();
				}
				if (OutWaitedSeconds != nullptr)
				{
					*OutWaitedSeconds = WaitedSeconds;
				}
				if (bStopping.load())
				{
					if (RhiSlot.IsValid())
					{
						FScopeLock Lock(&QueueLock);
						FreeRhiSlots.Add(MoveTemp(RhiSlot));
					}
					return EPushFrameResult::NotAccepting;
				}
				if (!RhiSlot.IsValid())
				{
					FScopeLock Lock(&StateLock);
					bPushWaitRanOut = true;
					++Counters.PushWaitTimeouts;
					return EPushFrameResult::WaitTimedOut;
				}
			}
			bPushWaitRanOut = false;
			if (!RhiSlot.IsValid())
			{
				FScopeLock Lock(&StateLock);
				++Counters.FramesDropped;
				return EPushFrameResult::CaptureRefused;
			}
		}

		if (LastRegionSize != FIntPoint::ZeroValue && RegionSize != LastRegionSize)
		{
			{
				FScopeLock Lock(&StateLock);
				++Counters.SizeChanges;
			}
			AddWarning(FString::Printf(TEXT("The source changed size from %dx%d to %dx%d; frames are scaled to the %dx%d encode size"),
				LastRegionSize.X, LastRegionSize.Y, RegionSize.X, RegionSize.Y, EncodeSize.X, EncodeSize.Y));
		}
		LastRegionSize = RegionSize;

		const double SampleSeconds = Settings.TimingMode == ETimingMode::WallClock ? Timing.CaptureSeconds : Timing.SampleSeconds;
		if (!bHasSampleTime)
		{
			const FRHITextureDesc& SourceDesc = Source->GetDesc();
			UE_LOGF(LogRealtimeRecorder, Log, "First frame from %ls: %dx%d %ls%ls, region %dx%d at (%d, %d)", *Producer->GetDescription(),
				SourceDesc.Extent.X, SourceDesc.Extent.Y, GPixelFormats[SourceDesc.Format].Name,
				EnumHasAnyFlags(SourceDesc.Flags, ETextureCreateFlags::SRGB) ? TEXT(" sRGB") : TEXT(""), RegionSize.X, RegionSize.Y, Region.Min.X, Region.Min.Y);
			FirstSampleSeconds = SampleSeconds;
			bHasSampleTime = true;
			TimelineZeroSeconds.store(SampleSeconds);
		}
		LastSampleSeconds = SampleSeconds;

		FFrameRecord Record;
		Record.FrameIndex = NextFrameIndex++;
		Record.EngineFrame = Timing.EngineFrame;
		Record.CaptureSeconds = Timing.CaptureSeconds;
		Record.SampleSeconds = SampleSeconds;
		Record.PresentationTime = FMath::RoundToInt64((SampleSeconds - FirstSampleSeconds) * MediaTimescale);

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
		TRefCountPtr<IPooledRenderTarget> CroppedTarget;
		{
			// One pass crops the region and converts whatever the source holds (A2B10G10R10 back buffers included) to BGRA8.
			// When the source is sRGB or float (sampled as linear), mark CroppedTexture SRGB so the ROP gamma-encodes back to sRGB;
			// PixelCapture's same-format CopyTexture then copies the sRGB bytes raw into its non-sRGB encode/readback texture.
			const FRHITextureDesc& SourceDesc = Source->GetDesc();
			const bool bLinearSource = Timing.bSourceIsLinear || SourceDesc.Format == PF_FloatRGBA || EnumHasAnyFlags(SourceDesc.Flags, ETextureCreateFlags::SRGB);
			const ETextureCreateFlags CroppedFlags = TexCreate_RenderTargetable | TexCreate_ShaderResource | (bLinearSource ? TexCreate_SRGB : TexCreate_None);
			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGTextureRef InputTexture = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Source, TEXT("RealtimeRecorderSource")));
			FRDGTextureRef CroppedTexture = GraphBuilder.CreateTexture(
				FRDGTextureDesc::Create2D(EncodeSize, PF_B8G8R8A8, FClearValueBinding::Black, CroppedFlags),
				TEXT("RealtimeRecorderCropped"));
			const FScreenPassTextureViewport InputViewport(InputTexture, FIntRect(Region.Min, Region.Min + RegionSize));
			// Main-view scene captures can resize the resource independently of the configured target.
			// Fit the live region into the fixed video frame without stretching it.
			const FIntRect OutputRect = FViewport::CalculateViewExtents(
				static_cast<float>(RegionSize.X) / RegionSize.Y, static_cast<float>(EncodeSize.X) / EncodeSize.Y,
				FIntRect(FIntPoint::ZeroValue, EncodeSize), EncodeSize);
			const FScreenPassTextureViewport OutputViewport(CroppedTexture, OutputRect);
			FGlobalShaderMap* const ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
			TShaderMapRef<FScreenPassVS> VertexShader(ShaderMap);
			FModifyAlphaSwizzleRgbaPS::FPermutationDomain PermutationVector;
			PermutationVector.Set<FModifyAlphaSwizzleRgbaPS::FConversionOp>(0);
			TShaderMapRef<FModifyAlphaSwizzleRgbaPS> PixelShader(ShaderMap, PermutationVector);
			FModifyAlphaSwizzleRgbaPS::FParameters* const Parameters = PixelShader->AllocateAndSetParameters(GraphBuilder, InputTexture, CroppedTexture);
			if (OutputRect.Size() != EncodeSize)
			{
				Parameters->RenderTargets[0].SetLoadAction(ERenderTargetLoadAction::EClear);
			}
			AddDrawScreenPass(GraphBuilder, RDG_EVENT_NAME("RealtimeRecorderCrop"), FScreenPassViewInfo(), OutputViewport, InputViewport,
				VertexShader, PixelShader, Parameters);
			GraphBuilder.QueueTextureExtraction(CroppedTexture, &CroppedTarget);
			GraphBuilder.Execute();
		}

		{
			FScopeLock Lock(&StateLock);
			++Counters.FramesAccepted;
		}
		const double SubmitSeconds = FPlatformTime::Seconds();
		if (bUseRhiCopyPool)
		{
			if (!RhiSlot->OutputFrame.IsValid())
			{
				RhiSlot->Fence = RHICreateGPUFence(TEXT("RealtimeRecorderCopyFence"));
				RhiSlot->OutputFrame = MakeShared<FPixelCaptureOutputFrameRHI>(Private::CreateRhiCopyTexture(RHICmdList, EncodeSize));
			}
			FRHITexture* const CroppedRHI = CroppedTarget->GetRHI();
			FRHITexture* const DestRHI = RhiSlot->OutputFrame->GetFrameTexture();
			RHICmdList.Transition({
				FRHITransitionInfo(CroppedRHI, ERHIAccess::Unknown, ERHIAccess::CopySrc),
				FRHITransitionInfo(DestRHI, ERHIAccess::Unknown, ERHIAccess::CopyDest),
			});
			RHICmdList.CopyTexture(CroppedRHI, DestRHI, {});
			RHICmdList.WriteGPUFence(RhiSlot->Fence);
			if (RHIGetInterfaceType() != ERHIInterfaceType::D3D11)
			{
				RHICmdList.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread);
			}
			{
				FScopeLock Lock(&QueueLock);
				FQueuedFrame& Queued = EncodeQueue.AddDefaulted_GetRef();
				Queued.Frame = RhiSlot->OutputFrame;
				Queued.RhiSlot = MoveTemp(RhiSlot);
				Queued.SubmitSeconds = SubmitSeconds;
				Queued.Record = Record;
			}
			WorkAvailable->Trigger();
		}
		else
		{
			TSharedPtr<Private::FFrameUserData> UserData = MakeShared<Private::FFrameUserData>();
			UserData->Record = Record;
			UserData->SubmitSeconds = SubmitSeconds;
			// Increment before Capture() so an immediate completion cannot decrement past zero.
			CapturesInFlight.fetch_add(1);
			{
				const FPixelCaptureInputFrameRHI InputFrame(CroppedTarget->GetRHI(), UserData);
				CpuCapturer->Capture(InputFrame);
			}
			// PixelCapture copies the frame's metadata into an output buffer only when it accepts the frame; a refused
			// frame (every buffer busy) never completes, so it is undone and counted here instead of being waited for.
			if (UserData.GetSharedReferenceCount() <= 1)
			{
				CapturesInFlight.fetch_sub(1);
				FScopeLock Lock(&StateLock);
				++Counters.FramesDropped;
				return EPushFrameResult::CaptureRefused;
			}
		}
		return EPushFrameResult::Accepted;
	}

	void FRealtimeRecording::OnCaptureComplete()
	{
		const TSharedPtr<IPixelCaptureOutputFrame> Output = CpuCapturer->ReadOutput();
		FScopeLock QueueGuard(&QueueLock);
		if (CapturesInFlight.load() == 0)
		{
			// Finalization already counted this readback as dropped.
			return;
		}
		ON_SCOPE_EXIT
		{
			CapturesInFlight.fetch_sub(1);
		};
		if (!Output.IsValid())
		{
			return;
		}
		const Private::FFrameUserData* const UserData = static_cast<const Private::FFrameUserData*>(Output->Metadata.UserData.Get());
		if (UserData == nullptr)
		{
			return;
		}
		const bool bFenceTimedOut = FPlatformTime::Seconds() - UserData->SubmitSeconds > Private::FenceTimeoutSeconds;

		// PixelCapture keeps only its newest finished frame; an Id that does not follow the last one is a lost frame.
		const uint64 FrameId = Output->Metadata.Id;
		int64 Lost = 0;
		if (FrameId <= LastCaptureId)
		{
			// Late out-of-order completion (already counted when the gap opened) or duplicate callback.
			Lost = 0;
		}
		else
		{
			Lost = LastCaptureId != 0 ? static_cast<int64>(FrameId - LastCaptureId - 1) : 0;
			LastCaptureId = FrameId;
			if (EncodeQueue.Num() < Private::MaxQueuedFrames)
			{
				FQueuedFrame& Queued = EncodeQueue.AddDefaulted_GetRef();
				Queued.Frame = Output;
				Queued.Record = UserData->Record;
				WorkAvailable->Trigger();
			}
			else
			{
				Lost += 1;
			}
		}
		if (Lost > 0 || bFenceTimedOut)
		{
			FScopeLock StateGuard(&StateLock);
			Counters.FramesDropped += Lost;
			Counters.FenceTimeouts += bFenceTimedOut ? 1 : 0;
		}
	}

	uint32 FRealtimeRecording::Run()
	{
		TArray<FEncodedAudioPacket> AudioPackets;
		for (;;)
		{
			bool bHasFrame = false;
			FQueuedFrame Frame;
			bool bMoreWork = false;
			{
				FScopeLock Lock(&QueueLock);
				if (!EncodeQueue.IsEmpty())
				{
					Frame = MoveTemp(EncodeQueue[0]);
					EncodeQueue.RemoveAt(0);
					bHasFrame = true;
				}
				AudioPackets = MoveTemp(AudioQueue);
				AudioQueue.Reset();
				bMoreWork = !EncodeQueue.IsEmpty() || !AudioQueue.IsEmpty();
			}
			// Frames from different sources may interleave; each source's own frames stay in order.
			if (bHasFrame)
			{
				if (Frame.RhiSlot.IsValid())
				{
					bool bFenceReady = Frame.RhiSlot->Fence->Poll();
					bool bFenceTimedOut = false;
					bool bRequestedD3D11Flush = false;
					while (!bFenceReady)
					{
						if (bStopRequested.load() && !bKeepOutputOnFinish.load())
						{
							break;
						}
						const double Elapsed = FPlatformTime::Seconds() - Frame.SubmitSeconds;
						if (Elapsed > Private::FenceTimeoutSeconds)
						{
							bFenceTimedOut = true;
							break;
						}
						if (RHIGetInterfaceType() == ERHIInterfaceType::D3D11 && !bRequestedD3D11Flush && Elapsed > 0.02 && !bStopRequested.load())
						{
							bRequestedD3D11Flush = true;
							ENQUEUE_RENDER_COMMAND(RealtimeRecorderD3D11Flush)(
								[](FRHICommandListImmediate& RHICmdList)
								{
									Private::FlushD3D11PendingFences(RHICmdList);
								});
						}
						FPlatformProcess::SleepNoStats(0.0005f);
						bFenceReady = Frame.RhiSlot->Fence->Poll();
					}
					if (bFenceReady)
					{
						Frame.RhiSlot->Fence->Clear();
						ProcessFrame(Frame);
						{
							FScopeLock Lock(&QueueLock);
							FreeRhiSlots.Add(MoveTemp(Frame.RhiSlot));
						}
						QueueSpaceAvailable->Trigger();
					}
					else
					{
						{
							FScopeLock Lock(&QueueLock);
							--RhiSlotsAllocated;
						}
						QueueSpaceAvailable->Trigger();
						if (bFenceTimedOut)
						{
							FScopeLock Lock(&StateLock);
							++Counters.FenceTimeouts;
							++Counters.FramesDropped;
						}
					}
				}
				else
				{
					ProcessFrame(Frame);
				}
			}
			if (!AudioPackets.IsEmpty())
			{
				FScopeLock SinkGuard(&SinkLock);
				for (const FEncodedAudioPacket& Packet : AudioPackets)
				{
					for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
					{
						if (!bSinksClosed && Sink->WantsEncodedAudio())
						{
							Sink->OnAudioPacket(Packet);
						}
					}
				}
				AudioPackets.Reset();
			}
			if (bMoreWork)
			{
				continue;
			}
			if (bStopRequested.load())
			{
				FScopeLock Lock(&QueueLock);
				if (EncodeQueue.IsEmpty() && AudioQueue.IsEmpty())
				{
					break;
				}
				continue;
			}
			WorkAvailable->Wait(FTimespan::FromMilliseconds(50));
		}
		if (Encoder.IsValid())
		{
			bool bClosedBeforeFlush = false;
			{
				FScopeLock SinkGuard(&SinkLock);
				bClosedBeforeFlush = bSinksClosed;
			}
			if (!bClosedBeforeFlush)
			{
				// Flush without holding SinkLock so a stalled flush cannot block FinishOnBackgroundThread from closing sinks.
				PacketScratch.Reset();
				FString FlushError;
				if (!Encoder->Flush(PacketScratch, FlushError))
				{
					EncoderFlushError = FlushError.IsEmpty() ? TEXT("video encoder flush failed") : FlushError;
					UE_LOGF(LogRealtimeRecorder, Warning, "Video encoder flush failed: %ls", *EncoderFlushError);
				}
				DeliverVideoPackets();
			}
		}
		// One exchange decides who owns the encoder from here: the stop, if this thread got here first, or this thread, if the
		// stop had already given up on it.
		int32 Expected = static_cast<int32>(EEncodeThreadHandOff::Running);
		if (!EncodeThreadHandOff.compare_exchange_strong(Expected, static_cast<int32>(EEncodeThreadHandOff::Exited)))
		{
			// Abandoned: tearing the encoder down here keeps that teardown, which may be what hangs, off whichever thread drops
			// the last reference to this recording.
			Encoder.Reset();
			ReleaseAbandoned();
		}
		return 0;
	}

	void FRealtimeRecording::Stop()
	{
		bStopRequested.store(true);
		if (WorkAvailable != nullptr)
		{
			WorkAvailable->Trigger();
		}
	}

	void FRealtimeRecording::ProcessFrame(FQueuedFrame& Frame)
	{
		bool bForceKeyframe = false;
		{
			FScopeLock SinkGuard(&SinkLock);
			if (bSinksClosed)
			{
				// The stop gave up on this thread: nothing it still holds is encoded, and no sink is touched.
				return;
			}
			for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
			{
				bForceKeyframe |= Sink->WantsKeyframeAt(Frame.Record.PresentationTime);
			}
		}
		PacketScratch.Reset();
		if (const int32 StallMs = Private::CVarEncodeStallMs.GetValueOnAnyThread(); StallMs > 0)
		{
			FPlatformProcess::SleepNoStats(static_cast<float>(StallMs) / 1000.0f);
		}
		FString EncodeError;
		if (!Encoder->Encode(*Frame.Frame, Frame.Record, bForceKeyframe, PacketScratch, EncodeError))
		{
			constexpr int32 MaxConsecutiveEncoderErrors = 5;
			++ConsecutiveEncoderErrors;
			int64 Errors = 0;
			{
				FScopeLock Lock(&StateLock);
				Errors = ++Counters.EncoderErrors;
				LastEncoderError = EncodeError;
				if (ConsecutiveEncoderErrors >= MaxConsecutiveEncoderErrors)
				{
					bFatalEncoderError = true;
				}
			}
			if (Errors <= MaxConsecutiveEncoderErrors)
			{
				UE_LOGF(LogRealtimeRecorder, Warning, "The encoder refused frame %d: %ls", Frame.Record.FrameIndex, *EncodeError);
			}
			return;
		}
		ConsecutiveEncoderErrors = 0;
		DeliverVideoPackets();
	}

	void FRealtimeRecording::DeliverVideoPackets()
	{
		FScopeLock SinkGuard(&SinkLock);
		if (bSinksClosed)
		{
			return;
		}
		for (const FEncodedVideoPacket& Packet : PacketScratch)
		{
			for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
			{
				Sink->OnVideoPacket(Packet);
			}
			FScopeLock Lock(&StateLock);
			++Counters.FramesEncoded;
			++Counters.FramesWritten;
			Counters.BytesEncoded += Packet.Data.Num();
			// Keep sample timing independent of the optional frame index.
			LastFrameDuration = Counters.FramesWritten == 1
				? static_cast<uint32>(FMath::RoundToInt64(static_cast<double>(MediaTimescale) / Settings.FrameRate))
				: static_cast<uint32>(FMath::Clamp<int64>(Packet.Frame.PresentationTime - LastPresentationTime, 1, MAX_uint32));
			LastPresentationTime = Packet.Frame.PresentationTime;
			if (Counters.FramesWritten <= Settings.MaxFrameRecords)
			{
				if (!FrameRecords.IsEmpty())
				{
					FrameRecords.Last().Duration = LastFrameDuration;
				}
				FrameRecords.Add(Packet.Frame);
			}
			else if (!FrameRecords.IsEmpty())
			{
				FrameRecords.Empty();
				Warnings.Add(TEXT("Frame index exceeded MaxFrameRecords and was discarded. Video recording continues."));
			}
			DurationSeconds = static_cast<double>(Packet.Frame.PresentationTime) / MediaTimescale + 1.0 / Settings.FrameRate;
		}
	}

	void FRealtimeRecording::Stop(EStopReason Reason, FOnFinished OnFinished)
	{
		BeginStop(Reason, true, MoveTemp(OnFinished));
	}

	void FRealtimeRecording::Discard(FOnFinished OnFinished)
	{
		BeginStop(EStopReason::Requested, false, MoveTemp(OnFinished));
	}

	FRecordingResult FRealtimeRecording::StopAndWait(EStopReason Reason)
	{
		BeginStop(Reason, true, nullptr);
		return WaitForResult();
	}

	FRecordingResult FRealtimeRecording::DiscardAndWait()
	{
		BeginStop(EStopReason::Requested, false, nullptr);
		return WaitForResult();
	}

	FRecordingResult FRealtimeRecording::SnapshotResultLocked() const
	{
		FRecordingResult Snapshot;
		Snapshot.FilePath = GetOutputPath();
		Snapshot.State = State;
		Snapshot.StopReason = StopReason;
		Snapshot.Counters = Counters;
		if (AudioPipeline.IsValid())
		{
			AudioPipeline->GetCounters(Snapshot.Counters);
		}
		Snapshot.EncodeSize = EncodeSize;
		Snapshot.VideoBackend = VideoBackend;
		Snapshot.AudioBackend = AudioBackend;
		Snapshot.DurationSeconds = DurationSeconds;
		Snapshot.Warnings = Warnings;
		Snapshot.Error = Error;
		return Snapshot;
	}

	FRecordingResult FRealtimeRecording::WaitForResult()
	{
		// A stop already underway finishes on a background task; this waits for it instead of returning a stale result.
		// Nothing that task waits on runs on the game thread, and each of its own waits is bounded, so this is too.
		// Counted from when the stop began, so stops started together (Deinitialize) share one window rather than adding up.
		double WaitStart = FPlatformTime::Seconds();
		{
			FScopeLock Lock(&StateLock);
			if (StopBeganSeconds > 0.0)
			{
				WaitStart = StopBeganSeconds;
			}
		}
		for (;;)
		{
			{
				FScopeLock Lock(&StateLock);
				if (State == ERecordingState::Finalized || State == ERecordingState::Discarded || State == ERecordingState::Failed)
				{
					return Result;
				}
				if (FPlatformTime::Seconds() - WaitStart > Private::StopWaitTimeoutSeconds)
				{
					FRecordingResult Unfinished = SnapshotResultLocked();
					Unfinished.Error = FString::Printf(TEXT("Timed out after %.0f s waiting for finalization. Output is still in use."), Private::StopWaitTimeoutSeconds);
					Lock.Unlock();
					UE_LOGF(LogRealtimeRecorder, Error, "%ls: %ls", *Unfinished.FilePath, *Unfinished.Error);
					return Unfinished;
				}
			}
			FPlatformProcess::SleepNoStats(0.001f);
		}
	}

	bool FRealtimeRecording::JoinEncodeThread()
	{
		if (EncodeThread == nullptr)
		{
			return true;
		}
		// FRunnableThread::Kill(true) has no timeout, and an encoder call that never returns (a GPU fault in the driver)
		// would hold this stop, and a shutdown waiting on it, forever.
		Stop();
		const double JoinStart = FPlatformTime::Seconds();
		while (EncodeThreadHandOff.load() != static_cast<int32>(EEncodeThreadHandOff::Exited) && FPlatformTime::Seconds() - JoinStart < Private::EncodeThreadJoinTimeoutSeconds)
		{
			FPlatformProcess::SleepNoStats(0.001f);
		}
		// The thread still runs in this object and its encoder if the exchange below wins; set up before it, so the thread sees
		// them when it returns.
		AbandonedThread = EncodeThread;
		AbandonedSelf = AsShared();
		int32 Expected = static_cast<int32>(EEncodeThreadHandOff::Running);
		if (!EncodeThreadHandOff.compare_exchange_strong(Expected, static_cast<int32>(EEncodeThreadHandOff::Abandoned)))
		{
			// It returned (even if only just now): joined, and the encoder is this stop's.
			AbandonedThread = nullptr;
			AbandonedSelf.Reset();
			EncodeThread->Kill(true);
			delete EncodeThread;
			EncodeThread = nullptr;
			return true;
		}
		EncodeThread = nullptr;
		AddWarning(FString::Printf(TEXT("The encoder did not return within %.0f s; the recording finalizes with the frames encoded so far, and the encode thread is left to return on its own."),
			Private::EncodeThreadJoinTimeoutSeconds));
		return false;
	}

	void FRealtimeRecording::ReleaseAbandoned()
	{
		// On a task: tearing down the encoder session may be what does not return, and nothing should wait on it.
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [Self = MoveTemp(AbandonedSelf)]() mutable
		{
			Self.Reset();
		});
	}

	void FRealtimeRecording::AddOnFinalized(FOnFinished Callback)
	{
		if (!Callback)
		{
			return;
		}
		bool bDone = false;
		FRecordingResult Snapshot;
		{
			FScopeLock Lock(&StateLock);
			bDone = State == ERecordingState::Finalized || State == ERecordingState::Discarded || State == ERecordingState::Failed;
			if (bDone)
			{
				Snapshot = Result;
			}
			else
			{
				FinishedCallbacks.Add(MoveTemp(Callback));
				return;
			}
		}
		if (IsInGameThread())
		{
			Callback(Snapshot);
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, [Callback = MoveTemp(Callback), Snapshot]()
			{
				Callback(Snapshot);
			});
		}
	}

	void FRealtimeRecording::BeginStop(EStopReason Reason, bool bKeepOutput, FOnFinished OnFinished)
	{
		check(IsInGameThread());
		{
			FScopeLock Lock(&StateLock);
			if (!bKeepOutput)
			{
				bKeepOutputOnFinish.store(false);
				bAcceptingFrames.store(false);
			}
			if (bStopping.load())
			{
				const bool bDone = State == ERecordingState::Finalized || State == ERecordingState::Discarded || State == ERecordingState::Failed;
				if (!bDone && OnFinished)
				{
					FinishedCallbacks.Add(MoveTemp(OnFinished));
					OnFinished = nullptr;
				}
				const FRecordingResult Snapshot = Result;
				Lock.Unlock();
				if (bDone && OnFinished)
				{
					OnFinished(Snapshot);
				}
				return;
			}
			bStopping.store(true);
			StopBeganSeconds = FPlatformTime::Seconds();
			StopReason = Reason;
			State = ERecordingState::Finalizing;
			if (OnFinished)
			{
				FinishedCallbacks.Add(MoveTemp(OnFinished));
			}
		}
		if (TickerHandle.IsValid())
		{
			FTSTicker::RemoveTicker(TickerHandle);
			TickerHandle.Reset();
		}
		// A push waiting for capacity must wake before the queued render-thread stop can run.
		QueueSpaceAvailable->Trigger();
		if (Encoder.IsValid())
		{
			Encoder->BeginClosing();
		}
		Producer->Stop();
		if (AudioProducer.IsValid())
		{
			AudioProducer->Stop();
			AudioProducer.Reset();
		}

		// Rendering commands run in order, so once this one runs all captures queued before Stop have been processed
		// and no earlier capture is still being submitted. StopAndWait finishes the same way and only waits (bounded)
		// for the result: finishing on the game thread would put the encoder, audio and muxer teardown, none of which
		// can be given a timeout, on the thread a shutdown needs back.
		ENQUEUE_RENDER_COMMAND(RealtimeRecorderStop)(
			[This = AsShared()](FRHICommandListImmediate& RHICmdList)
			{
				This->bAcceptingFrames.store(false);
				if (RHIGetInterfaceType() == ERHIInterfaceType::D3D11 && (This->bUseRhiCopyPool || This->CapturesInFlight.load() > 0))
				{
					Private::FlushD3D11PendingFences(RHICmdList);
				}
				UE::Tasks::Launch(UE_SOURCE_LOCATION, [This]() { This->FinishOnBackgroundThread(); });
			});
	}

	void FRealtimeRecording::FinishOnBackgroundThread()
	{
		const double DrainStart = FPlatformTime::Seconds();
		while (CapturesInFlight.load() > 0 && FPlatformTime::Seconds() - DrainStart < Private::CaptureDrainTimeoutSeconds)
		{
			FPlatformProcess::SleepNoStats(0.001f);
		}
		if (AudioPipeline.IsValid())
		{
			// Its last packets reach the encode thread's queue before that thread drains and stops.
			AudioPipeline->StopAndFlush();
		}
		int32 PendingCaptures;
		{
			FScopeLock QueueGuard(&QueueLock);
			PendingCaptures = CapturesInFlight.exchange(0);
		}
		if (PendingCaptures > 0)
		{
			FScopeLock StateGuard(&StateLock);
			Counters.FramesDropped += PendingCaptures;
		}
		const bool bEncodeThreadJoined = JoinEncodeThread();
		if (bEncodeThreadJoined && Encoder.IsValid())
		{
			// The encoder is done once its thread is joined; torn down now, before the muxer finishes and the result goes out, so
			// a recording started meanwhile (on RHIs with one session at a time) gets the session; on a task with a bounded wait,
			// since that teardown is what hung on Linux after a CUDA fault.
			const TSharedRef<std::atomic<bool>> bTornDown = MakeShared<std::atomic<bool>>(false);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Released = MoveTemp(Encoder), bTornDown]() mutable
			{
				Released.Reset();
				bTornDown->store(true);
			});
			const double TeardownStart = FPlatformTime::Seconds();
			while (!bTornDown->load() && FPlatformTime::Seconds() - TeardownStart < Private::EncoderTeardownWaitSeconds)
			{
				FPlatformProcess::SleepNoStats(0.001f);
			}
			if (!bTornDown->load())
			{
				AddWarning(FString::Printf(TEXT("The encoder session did not close within %.0f s; the recording is final, and the session is released when its teardown returns."),
					Private::EncoderTeardownWaitSeconds));
			}
		}

		{
			FScopeLock SinkGuard(&SinkLock);
			bSinksClosed = true;
		}

		bool bKeepOutput = bKeepOutputOnFinish.load();
		TArray<FString> SinkErrors;
		if (bKeepOutput)
		{
			int64 FrameEncodeErrors = 0;
			int64 AudioEncodeErrors = 0;
			FString LastFrameEncodeError;
			{
				FScopeLock Lock(&StateLock);
				if (AudioPipeline.IsValid())
				{
					AudioPipeline->GetCounters(Counters);
				}
				FrameEncodeErrors = Counters.EncoderErrors;
				AudioEncodeErrors = Counters.AudioEncoderErrors;
				LastFrameEncodeError = LastEncoderError;
			}
			if (FrameEncodeErrors > 0)
			{
				SinkErrors.Add(FString::Printf(TEXT("video encoder failed on %lld frame(s): %s"), FrameEncodeErrors, *LastFrameEncodeError));
			}
			if (bAudioQueueOverflow.load())
			{
				SinkErrors.Add(TEXT("encoded audio queue overflowed; audio packets were lost"));
			}
			if (AudioEncodeErrors > 0)
			{
				SinkErrors.Add(FString::Printf(TEXT("audio encoder failed on %lld chunk(s)"), AudioEncodeErrors));
			}
		}
		if (bEncodeThreadJoined && bKeepOutput && !EncoderFlushError.IsEmpty())
		{
			SinkErrors.Add(FString::Printf(TEXT("video encoder flush failed: %s"), *EncoderFlushError));
		}
		TArray<TSharedRef<FRecordedFile>> CreatedFiles;
		for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
		{
			FString SinkError;
			const bool bSinkFinished = Sink->Finish(bKeepOutput, SinkError);
			if (!bSinkFinished)
			{
				SinkErrors.Add(FString::Printf(TEXT("%s: %s"), *Sink->GetDescription(), *SinkError));
			}
			if (bKeepOutput)
			{
				Sink->GetCreatedFiles(CreatedFiles);
			}
		}
		auto DeleteFinalizedOutputs = [&SinkErrors, &CreatedFiles]()
		{
			SinkErrors.Reset();
			for (const TSharedRef<FRecordedFile>& File : CreatedFiles)
			{
				if (!File->DeleteIfOwned())
				{
					SinkErrors.Add(FString::Printf(TEXT("could not discard '%s'"), *File->Path));
				}
			}
			CreatedFiles.Reset();
		};

		TArray<FOnFinished> Callbacks;
		FRecordingResult Finished;
		for (;;)
		{
			{
				FScopeLock Lock(&StateLock);
				if (bKeepOutput && !bKeepOutputOnFinish.load())
				{
					// Discard arrived while sinks were finalizing (or right before acquiring StateLock): delete outputs before transitioning to terminal state.
					bKeepOutput = false;
				}
				else
				{
					// Match the muxer: the last sample repeats the preceding duration, or one nominal frame.
					if (!FrameRecords.IsEmpty())
					{
						FrameRecords.Last().Duration = LastFrameDuration;
					}
					DurationSeconds = static_cast<double>(LastPresentationTime + LastFrameDuration) / MediaTimescale;
					State = !SinkErrors.IsEmpty() ? ERecordingState::Failed : bKeepOutput ? ERecordingState::Finalized : ERecordingState::Discarded;
					Error = FString::Join(SinkErrors, TEXT("; "));
					Result = SnapshotResultLocked();
					Result.CreatedFiles = MoveTemp(CreatedFiles);
					Finished = Result;
					Callbacks = MoveTemp(FinishedCallbacks);
					FinishedCallbacks.Reset();
					break;
				}
			}
			DeleteFinalizedOutputs();
		}
		UE_LOGF(LogRealtimeRecorder, Log,
			"Recording %ls (%ls, stop reason %ls): %.2f s at %dx%d, source frames %lld, accepted %lld, encoded %lld, written %lld, dropped %lld, late slots %lld, fence timeouts %lld, encoder errors %lld, %lld bytes, size changes %d, backend %ls%ls%ls",
			*Finished.FilePath, LexToString(Finished.State), LexToString(Finished.StopReason), Finished.DurationSeconds, EncodeSize.X, EncodeSize.Y,
			Finished.Counters.SourceFrames, Finished.Counters.FramesAccepted, Finished.Counters.FramesEncoded, Finished.Counters.FramesWritten,
			Finished.Counters.FramesDropped, Finished.Counters.LateSlots, Finished.Counters.FenceTimeouts, Finished.Counters.EncoderErrors,
			Finished.Counters.BytesEncoded, Finished.Counters.SizeChanges, VideoBackend.IsEmpty() ? TEXT("none") : *VideoBackend,
			Finished.Error.IsEmpty() ? TEXT("") : TEXT(", error: "), *Finished.Error);

		if (!Callbacks.IsEmpty())
		{
			AsyncTask(ENamedThreads::GameThread, [Callbacks = MoveTemp(Callbacks), Finished]()
			{
				for (const FOnFinished& Callback : Callbacks)
				{
					Callback(Finished);
				}
			});
		}
	}
}
