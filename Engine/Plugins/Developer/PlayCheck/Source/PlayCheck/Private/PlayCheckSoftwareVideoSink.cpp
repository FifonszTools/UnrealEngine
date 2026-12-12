// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PlayCheckSoftwareVideoSink.h"
#include "PlayCheckModule.h"
#include "PlayCheckMp4Encoder.h"
#include "PlayCheckWindowFrameReader.h"

#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/RunnableThread.h"
#include "Misc/Paths.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if !UE_BUILD_SHIPPING
static TAutoConsoleVariable<int32> CVarPlayCheckGpuRecorderDebugEncodeDelayMs(
	TEXT("capture.GpuRecorderDebugEncodeDelayMs"),
	0,
	TEXT("Debug: N > 0 makes the software encoder sleep N milliseconds before it encodes each frame, so an encoder that\n")
	TEXT("cannot keep up is reproducible: a capture.GpuRecorder run waits for it (capture_encoder_waits in the manifest).\n")
	TEXT("Not in shipping builds."),
	ECVF_Cheat);
#endif

// Sleeps for capture.GpuRecorderDebugEncodeDelayMs before each frame the worker encodes. Not in shipping builds.
static void SleepPlayCheckDebugEncodeDelay()
{
#if !UE_BUILD_SHIPPING
	if (const int32 DelayMs = FMath::Clamp(CVarPlayCheckGpuRecorderDebugEncodeDelayMs.GetValueOnAnyThread(), 0, 10000); DelayMs > 0)
	{
		FPlatformProcess::SleepNoStats(DelayMs / 1000.0f);
	}
#endif
}

namespace PlayCheckSoftwareVideoSinkPrivate
{
	// Media Foundation's fragmented mp4 sink keeps time in Fps * 1000 ticks a second.
	constexpr int64 Mp4TicksPerFrame = 1000;
	constexpr int64 HundredNanosecondsPerSecond = 10000000;
}

int64 FPlayCheckSoftwareVideoSink::HnsToMp4Ticks(const int64 TimeHns, const int32 InFps)
{
	const int64 TicksPerSecond = static_cast<int64>(InFps) * PlayCheckSoftwareVideoSinkPrivate::Mp4TicksPerFrame;
	return (FMath::Max<int64>(0, TimeHns) * TicksPerSecond + PlayCheckSoftwareVideoSinkPrivate::HundredNanosecondsPerSecond / 2) / PlayCheckSoftwareVideoSinkPrivate::HundredNanosecondsPerSecond;
}

int64 FPlayCheckSoftwareVideoSink::Mp4TicksToHns(const int64 Ticks, const int32 InFps)
{
	const int64 TicksPerSecond = static_cast<int64>(InFps) * PlayCheckSoftwareVideoSinkPrivate::Mp4TicksPerFrame;
	return (Ticks * PlayCheckSoftwareVideoSinkPrivate::HundredNanosecondsPerSecond + TicksPerSecond / 2) / TicksPerSecond;
}

int64 FPlayCheckSoftwareVideoSink::SnapToMp4Clock(const int64 TimeHns, const int32 InFps)
{
	return Mp4TicksToHns(HnsToMp4Ticks(TimeHns, InFps), InFps);
}

int64 FPlayCheckSoftwareVideoSink::GetFrameTimeOnMp4Clock(const int64 FrameNumber, const int32 InFps)
{
	return Mp4TicksToHns(FrameNumber * PlayCheckSoftwareVideoSinkPrivate::Mp4TicksPerFrame, InFps);
}

FPlayCheckSoftwareVideoSink::FPlayCheckSoftwareVideoSink() = default;

FPlayCheckSoftwareVideoSink::~FPlayCheckSoftwareVideoSink()
{
	if (Thread != nullptr)
	{
		Abandon();
	}
	if (WakeEvent != nullptr)
	{
		FPlatformProcess::ReturnSynchEventToPool(WakeEvent);
		WakeEvent = nullptr;
	}
}

bool FPlayCheckSoftwareVideoSink::Start(const FString& AbsoluteMp4Path, const int32 InFps, const int32 InKeyframeIntervalFrames)
{
	check(IsInGameThread());
	check(Thread == nullptr);
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		StartError = TEXT("Media Foundation is not installed on this machine, so the software encoder cannot write the realtime mp4");
		return false;
	}
	Mp4Path = AbsoluteMp4Path;
	Fps = FMath::Max(1, InFps);
	KeyframeIntervalFrames = FMath::Max(1, InKeyframeIntervalFrames);
	WakeEvent = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset=*/false);
	Thread = FRunnableThread::Create(this, TEXT("PlayCheckSoftwareVideoSink"), 0, TPri_BelowNormal);
	if (Thread == nullptr)
	{
		StartError = TEXT("the software encoder's worker thread could not start");
		return false;
	}
	UE_LOGF(LogPlayCheck, Log, "FPlayCheckSoftwareVideoSink: encoding %ls in software (Media Foundation H.264) at %d fps, a keyframe at least every %.0f s, %d frames queued at most",
		*Mp4Path, Fps, FPlayCheckRealtimeRecorder::KeyframeIntervalSeconds, MaxQueuedFrames);
	return true;
}

bool FPlayCheckSoftwareVideoSink::Submit(FPlayCheckSoftwareVideoFrame&& Frame, const double DeadlineSeconds)
{
	check(IsInGameThread());
	++FramesSubmitted;
	for (;;)
	{
		if (Thread == nullptr || bFailed.load())
		{
			return false;
		}
		{
			FScopeLock ScopeLock(&QueueLock);
			// The frames the worker holds unwritten still count, so no more than MaxQueuedFrames ever wait.
			if (!bEndRequested && Queue.Num() + FramesTakenUnwritten < MaxQueuedFrames)
			{
				Queue.Add(MoveTemp(Frame));
				break;
			}
			if (bEndRequested || FPlatformTime::Seconds() >= DeadlineSeconds)
			{
				return false;
			}
		}
		// Only at a recording's stop, where no frame follows.
		WakeEvent->Trigger();
		FPlatformProcess::SleepNoStats(0.001f);
	}
	WakeEvent->Trigger();
	return true;
}

uint32 FPlayCheckSoftwareVideoSink::Run()
{
	for (;;)
	{
		TArray<FPlayCheckSoftwareVideoFrame> Taken;
		bool bEnd = false;
		bool bAbandon = false;
		{
			FScopeLock ScopeLock(&QueueLock);
			Taken = MoveTemp(Queue);
			Queue.Reset();
			FramesTakenUnwritten = Taken.Num() + (Held.IsSet() ? 1 : 0);
			bEnd = bEndRequested;
			bAbandon = bAbandonRequested;
		}
		// Asked between frames too, so an abandon never waits for the rest of a batch to encode.
		for (int32 Index = 0; Index < Taken.Num() && !bAbandon; ++Index)
		{
			if (!bFailed.load())
			{
				WriteFrame_Worker(MoveTemp(Taken[Index]));
			}
			FScopeLock ScopeLock(&QueueLock);
			FramesTakenUnwritten = Taken.Num() - Index - 1 + (Held.IsSet() ? 1 : 0);
			bAbandon = bAbandonRequested;
		}
		if (bAbandon)
		{
			if (Encoder.IsValid())
			{
				Encoder->Abandon();
				Encoder.Reset();
			}
			Outcome.bOk = false;
			Outcome.Error = TEXT("the realtime recording was abandoned before its mp4 was finalized");
			return 0;
		}
		if (bEnd)
		{
			FinishOnWorker();
			return 0;
		}
		WakeEvent->Wait();
	}
}

void FPlayCheckSoftwareVideoSink::Stop()
{
	FScopeLock ScopeLock(&QueueLock);
	bAbandonRequested = true;
	if (WakeEvent != nullptr)
	{
		WakeEvent->Trigger();
	}
}

void FPlayCheckSoftwareVideoSink::WriteFrame_Worker(FPlayCheckSoftwareVideoFrame&& Frame)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(PlayCheckSoftwareVideoSink_WriteFrame);
	SleepPlayCheckDebugEncodeDelay();
	if (!Encoder.IsValid())
	{
		if (Frame.Size.X < MinFrameSide || Frame.Size.Y < MinFrameSide)
		{
			Outcome.Error = FString::Printf(TEXT("the software H.264 encoder takes frames of at least %dx%d, not %dx%d"), MinFrameSide, MinFrameSide,
				Frame.Size.X, Frame.Size.Y);
			bFailed.store(true);
			return;
		}
		FPlayCheckMp4EncoderOptions EncoderOptions;
		EncoderOptions.bThrottleWrites = true;
		EncoderOptions.bLowLatency = true;
		Encoder = MakeUnique<FPlayCheckMp4Encoder>();
		if (!Encoder->Initialize(Mp4Path, Frame.Size.X, Frame.Size.Y, Fps, KeyframeIntervalFrames, EncoderOptions))
		{
			Outcome.Error = FString::Printf(TEXT("the software encoder could not open at %dx%d: %s"), Frame.Size.X, Frame.Size.Y, *Encoder->GetLastError());
			Encoder->Abandon();
			Encoder.Reset();
			bFailed.store(true);
			return;
		}
		Outcome.EncodedSize = FIntPoint(Encoder->GetEncodedWidth(), Encoder->GetEncodedHeight());
		if (!Encoder->CanForceKeyframes())
		{
			UE_LOGF(LogPlayCheck, Warning, "FPlayCheckSoftwareVideoSink: the H.264 encoder takes no forced keyframes, so %ls gets one every %d frames whatever their times",
				*Mp4Path, KeyframeIntervalFrames);
		}
	}
	int64 Ticks = HnsToMp4Ticks(Frame.TimeHns, Fps);
	if (LastTicks >= 0 && Ticks <= LastTicks)
	{
		Ticks = LastTicks + 1;
		++Outcome.RetimedFrames;
	}
	LastTicks = Ticks;
	Frame.TimeHns = Mp4TicksToHns(Ticks, Fps);
	if (Held.IsSet())
	{
		WriteHeld_Worker(Ticks);
	}
	Held = MoveTemp(Frame);
	HeldTicks = Ticks;
}

void FPlayCheckSoftwareVideoSink::WriteHeld_Worker(const int64 NextTicks)
{
	check(Held.IsSet() && Encoder.IsValid());
	const FPlayCheckSoftwareVideoFrame& Frame = Held.GetValue();
	const int64 EndTicks = NextTicks > HeldTicks ? NextTicks : HeldTicks + PlayCheckSoftwareVideoSinkPrivate::Mp4TicksPerFrame;
	const int64 DurationHns = Mp4TicksToHns(EndTicks, Fps) - Frame.TimeHns;
	const double FrameSeconds = static_cast<double>(Frame.TimeHns) / PlayCheckSoftwareVideoSinkPrivate::HundredNanosecondsPerSecond;
	const bool bForceKeyframe = FPlayCheckRealtimeRecorder::IsKeyframeDue(Encoder->GetFramesWritten(), FrameSeconds, LastKeyframeSeconds, 1.0 / Fps);
	const bool bWritten = Encoder->WriteFrameInPlaceAt(Frame.Size.X, Frame.Size.Y, [&Frame](FColor* const OutPixels)
		{
			// The I420 conversion reads no alpha, so the surface's is left as it is.
			UE::PlayCheck::ConvertSurfaceToBGRA(Frame.SurfaceBytes.GetData(), Frame.Size.X, Frame.Size.X, Frame.Size.Y, Frame.Format, OutPixels);
		}, Frame.TimeHns, DurationHns, bForceKeyframe);
	if (!bWritten)
	{
		++FailedWrites;
		if (FailedWrites == 1)
		{
			UE_LOGF(LogPlayCheck, Warning, "FPlayCheckSoftwareVideoSink: a frame failed to encode (%ls); later failures are counted, not logged",
				*Encoder->GetLastError());
		}
	}
	else
	{
		LastKeyframeSeconds = bForceKeyframe ? FrameSeconds : LastKeyframeSeconds;
		// Its keyframe flag is the file's, read once the mp4 is finalized.
		Outcome.MuxedFrames.Add(FPlayCheckMuxedFrame{ Frame.TimeHns, DurationHns, bForceKeyframe, Frame.EngineFrame, Frame.PresentWallClockSeconds });
	}
	Held.Reset();
}

void FPlayCheckSoftwareVideoSink::FinishOnWorker()
{
	if (Encoder.IsValid() && Held.IsSet())
	{
		WriteHeld_Worker(/*NextTicks=*/-1);
	}
	if (!Encoder.IsValid())
	{
		if (Outcome.Error.IsEmpty())
		{
			Outcome.Error = TEXT("no frame reached the software encoder");
		}
		return;
	}
	Outcome.FramesWritten = Encoder->GetFramesWritten();
	if (!Encoder->Finalize())
	{
		// As on the hardware path: the partial is the only copy of what was encoded. Read once closed.
		const FString PartialPath = Encoder->GetPartialPath();
		Encoder->AbandonKeepingPartial();
		Outcome.Error = FString::Printf(TEXT("the software encoder could not finalize the realtime mp4 (%s); %s is kept, and is %s"),
			*Encoder->GetLastError(), *FPaths::GetCleanFilename(PartialPath), DescribePlayCheckMp4Contents(ReadPlayCheckMp4Contents(PartialPath)));
		Encoder.Reset();
		return;
	}
	const int64 SamplesEncoded = Encoder->GetSamplesEncoded();
	const FString PartialPath = Encoder->GetPartialPath();
	Encoder.Reset();
	TArray<bool> IsSync;
	const bool bSyncRead = ReadPlayCheckMp4SyncSamples(Mp4Path, IsSync) && IsSync.Num() == Outcome.MuxedFrames.Num();
	if (Outcome.FramesWritten == 0)
	{
		Outcome.Error = TEXT("the software encoder finalized an mp4 with no frames");
	}
	else if (SamplesEncoded >= 0 && SamplesEncoded != Outcome.FramesWritten)
	{
		Outcome.Error = FString::Printf(TEXT("the software encoder emitted %lld samples for the %d frames written, so the mp4 does not hold the frames as they were written"),
			SamplesEncoded, Outcome.FramesWritten);
	}
	else if (!bSyncRead)
	{
		Outcome.Error = FString::Printf(TEXT("the finalized mp4's samples could not be matched to the %d frames written (%d read back), so its frame index would be wrong"),
			Outcome.MuxedFrames.Num(), IsSync.Num());
	}
	else if (FailedWrites > 0)
	{
		Outcome.Error = FString::Printf(TEXT("%d of %d frames failed to encode, so the mp4 is missing them and the frames after each play early"),
			FailedWrites, Outcome.FramesWritten + FailedWrites);
	}
	if (!Outcome.Error.IsEmpty())
	{
		// As on the hardware path, a failed mp4 is not left published.
		Outcome.Error += IFileManager::Get().Move(*PartialPath, *Mp4Path, /*bReplace=*/false)
			? FString::Printf(TEXT("; it is kept as %s"), *FPaths::GetCleanFilename(PartialPath))
			: FString::Printf(TEXT("; it could not be moved back to %s, so it stays as %s"), *FPaths::GetCleanFilename(PartialPath), *FPaths::GetCleanFilename(Mp4Path));
	}
	if (bSyncRead)
	{
		for (int32 Index = 0; Index < IsSync.Num(); ++Index)
		{
			Outcome.MuxedFrames[Index].bKeyframe = IsSync[Index];
		}
	}
	if (Outcome.RetimedFrames > 0)
	{
		Outcome.Note = FString::Printf(TEXT("%d frames came no later than the frame before them and were moved one mp4 tick after it, as mp4_frames.jsonl lists them"),
			Outcome.RetimedFrames);
	}
	Outcome.bOk = Outcome.Error.IsEmpty();
}

FPlayCheckSoftwareVideoSink::FOutcome FPlayCheckSoftwareVideoSink::Finish()
{
	check(IsInGameThread());
	check(!bFinished);
	bFinished = true;
	if (Thread == nullptr)
	{
		FOutcome Failed;
		Failed.Error = StartError;
		Failed.FramesSubmitted = FramesSubmitted;
		Failed.DroppedFrames = FramesSubmitted;
		return Failed;
	}
	{
		FScopeLock ScopeLock(&QueueLock);
		bEndRequested = true;
	}
	WakeEvent->Trigger();
	// The end of a recording: at most MaxQueuedFrames encodes, what the throttled writer still holds, and the container's
	// finalize.
	TRACE_CPUPROFILER_EVENT_SCOPE(PlayCheckSoftwareVideoSink_Finish);
	const double FinishStartSeconds = FPlatformTime::Seconds();
	Thread->WaitForCompletion();
	delete Thread;
	Thread = nullptr;
	Outcome.FramesSubmitted = FramesSubmitted;
	Outcome.DroppedFrames = FramesSubmitted - Outcome.MuxedFrames.Num();
	UE_LOGF(LogPlayCheck, Log, "FPlayCheckSoftwareVideoSink: %ls in %.0f ms -- %d of %d frames written at %dx%d, %d dropped, %d retimed%ls%ls",
		Outcome.bOk ? TEXT("finalized") : TEXT("failed"), (FPlatformTime::Seconds() - FinishStartSeconds) * 1000.0, Outcome.MuxedFrames.Num(), FramesSubmitted,
		Outcome.EncodedSize.X, Outcome.EncodedSize.Y, Outcome.DroppedFrames, Outcome.RetimedFrames,
		Outcome.Error.IsEmpty() ? TEXT("") : TEXT(": "), *Outcome.Error);
	return MoveTemp(Outcome);
}

void FPlayCheckSoftwareVideoSink::Abandon()
{
	check(IsInGameThread());
	if (Thread == nullptr)
	{
		return;
	}
	{
		FScopeLock ScopeLock(&QueueLock);
		bAbandonRequested = true;
	}
	WakeEvent->Trigger();
	Thread->WaitForCompletion();
	delete Thread;
	Thread = nullptr;
	bFinished = true;
}
