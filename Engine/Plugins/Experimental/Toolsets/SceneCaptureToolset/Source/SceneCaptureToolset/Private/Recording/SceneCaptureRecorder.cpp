// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Recording/SceneCaptureRecorder.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#if WITH_SCENECAPTURE_REALTIME_RECORDER
#include "RealtimeRecorderSubsystem.h"
#include "RealtimeRecording.h"
#endif
#include "Recording/RecordingIndicator.h"
#include "Recording/RecordingRetention.h"
#if WITH_SCENECAPTURE_REALTIME_RECORDER
#include "RecorderAudioProducer.h"
#include "RecorderSink.h"
#include "RecorderVideoEncoder.h"
#include "RecorderVideoProducer.h"
#include "Sound/SoundSubmix.h"
#endif
#include "SceneCaptureToolset.h"
#include "SceneCaptureToolsetLog.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_EDITOR
#include "Editor.h"
#include "Editor/EditorEngine.h"
#endif

namespace
{
	TAutoConsoleVariable<float> CVarMaxRecordingSeconds(TEXT("r.SceneCaptureToolset.MaxRecordingSeconds"), 600.f,
		TEXT("Longest viewport recording, in seconds. Longer requests are clamped and reported in warnings."));
	TAutoConsoleVariable<int32> CVarRecordingsDiskBudgetMB(TEXT("r.SceneCaptureToolset.RecordingsDiskBudgetMB"), 4096,
		TEXT("After each viewport recording finalizes, older recordings in Saved/Recordings are deleted, oldest first, until the folder is under this many MB. ")
		TEXT("The newest recording is always kept, so it alone can exceed the budget."));
	TAutoConsoleVariable<int32> CVarRecordingMinFreeDiskMB(TEXT("r.SceneCaptureToolset.RecordingMinFreeDiskMB"), 1024,
		TEXT("A viewport recording stops, keeping what it captured, when free disk space on its volume falls below this many MB."));
	TAutoConsoleVariable<int32> CVarRecordingBitrateKbps(TEXT("r.SceneCaptureToolset.RecordingBitrateKbps"), 12000,
		TEXT("Target H.264 bitrate of viewport recordings, in kilobits per second."));

#if WITH_SCENECAPTURE_REALTIME_RECORDER
	constexpr int64 BytesPerMB = 1024 * 1024;
	/** With FrameRate 0 and no audio, the nominal rate only sizes the last frame's duration. */
	constexpr int32 EveryFrameNominalFrameRate = 60;
	/** The Realtime Recorder's range for a recording's nominal frame rate. */
	constexpr int32 MinNominalFrameRate = 1;
	constexpr int32 MaxNominalFrameRate = 120;

	const TCHAR* const CanceledByUserError = TEXT("The user canceled this recording and it was discarded. Ask the user before recording again.");
	const TCHAR* const ZeroFramesError = TEXT("The viewport produced no frames while recording; nothing was saved.");
	const TCHAR* const ShutdownError = TEXT("The editor shut down before the recording could be saved.");

	/** The recorder's nominal rate for Options, which also sizes the last frame's duration in the result. */
	int32 GetNominalFrameRate(const FSceneCaptureRecordingOptions& Options)
	{
		if (Options.FrameRate == 0.f)
		{
			return Options.bCaptureAudio ? MaxNominalFrameRate : EveryFrameNominalFrameRate;
		}
		return FMath::CeilToInt32(FMath::Clamp(Options.FrameRate, static_cast<float>(MinNominalFrameRate), static_cast<float>(MaxNominalFrameRate)));
	}

	FString ToVirtualPath(const FString& FilesystemPath)
	{
		FString SavedDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
		if (!SavedDirectory.EndsWith(TEXT("/")))
		{
			SavedDirectory += TEXT("/");
		}
		FString Relative = FilesystemPath;
		if (FPaths::IsUnderDirectory(FilesystemPath, SavedDirectory) && FPaths::MakePathRelativeTo(Relative, *SavedDirectory))
		{
			return TEXT("/Saved/") + Relative;
		}
		return FilesystemPath;
	}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

	TOptional<FSceneCaptureWorldInfo> FindWorldInfo(const UWorld* World)
	{
		if (!World)
		{
			return {};
		}
		for (const FSceneCaptureWorldInfo& Info : USceneCaptureToolset::ListWorlds())
		{
			if (Info.World == World)
			{
				return Info;
			}
		}
		return {};
	}

	UE::SceneCaptureToolset::Recording::FRecorderHooks MakeDefaultHooks()
	{
		UE::SceneCaptureToolset::Recording::FRecorderHooks Hooks;
		Hooks.Now = []()
		{
			return FPlatformTime::Seconds();
		};
		Hooks.FreeDiskBytes = [](const FString& Directory) -> TOptional<uint64>
		{
			uint64 TotalBytes = 0;
			uint64 FreeBytes = 0;
			if (FPlatformMisc::GetDiskTotalAndFreeSpace(Directory, TotalBytes, FreeBytes))
			{
				return FreeBytes;
			}
			return {};
		};
		Hooks.CreateSource = [](const FSceneCaptureRecordingOptions& Options, FIntPoint& OutOutputSize, FString& OutError)
		{
			return UE::SceneCaptureToolset::Recording::CreateViewportFrameSource(Options, OutOutputSize, OutError);
		};
		Hooks.FindWorldInfo = &FindWorldInfo;
		Hooks.RecordingsDirectory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Recordings")));
		return Hooks;
	}

#if WITH_SCENECAPTURE_REALTIME_RECORDER
	uint64 GetFreeDiskFloorBytes()
	{
		return static_cast<uint64>(FMath::Max(0, CVarRecordingMinFreeDiskMB.GetValueOnGameThread())) * BytesPerMB;
	}

	ESceneCaptureRecordingStopReason ToToolsetStopReason(UE::RealtimeRecorder::EStopReason Reason, ESceneCaptureRecordingStopReason LimitReason)
	{
		using UE::RealtimeRecorder::EStopReason;
		switch (Reason)
		{
		case EStopReason::DurationLimit: return LimitReason;
		case EStopReason::ViewportClosed: return ESceneCaptureRecordingStopReason::ViewportClosed;
		case EStopReason::DiskSpace: return ESceneCaptureRecordingStopReason::DiskSpace;
		case EStopReason::Error: return ESceneCaptureRecordingStopReason::Error;
		default: return ESceneCaptureRecordingStopReason::Requested;
		}
	}

	UE::RealtimeRecorder::EStopReason ToRecorderStopReason(ESceneCaptureRecordingStopReason Reason)
	{
		using UE::RealtimeRecorder::EStopReason;
		switch (Reason)
		{
		case ESceneCaptureRecordingStopReason::DurationLimit: return EStopReason::DurationLimit;
		case ESceneCaptureRecordingStopReason::ViewportClosed: return EStopReason::ViewportClosed;
		case ESceneCaptureRecordingStopReason::DiskSpace: return EStopReason::DiskSpace;
		case ESceneCaptureRecordingStopReason::Error: return EStopReason::Error;
		default: return EStopReason::Requested;
		}
	}

	/** Passes on frames at most every Interval seconds of capture time, each stamped with its capture time. Render thread. */
	class FPacingReceiver final : public UE::RealtimeRecorder::IVideoFrameReceiver
	{
	public:
		FPacingReceiver(const TSharedRef<UE::RealtimeRecorder::IVideoFrameReceiver, ESPMode::ThreadSafe>& InDownstream, double InInterval)
			: Downstream(InDownstream)
			, Interval(InInterval)
		{
		}

		virtual void OnSourceFrame_RenderThread(FRHITexture* Source, const FIntRect& Region, const UE::RealtimeRecorder::FFrameTiming& Timing) override
		{
			if (Interval > 0.0)
			{
				// A quarter interval of slack, so a viewport presenting at exactly the requested rate keeps every frame.
				if (bHaveFrame && Timing.CaptureSeconds + 0.25 * Interval < NextDueSeconds)
				{
					return;
				}
				// No burst of catch-up frames after a hitch.
				NextDueSeconds = bHaveFrame ? FMath::Max(NextDueSeconds + Interval, Timing.CaptureSeconds + 0.5 * Interval) : Timing.CaptureSeconds + Interval;
			}
			if (bHaveFrame && Timing.CaptureSeconds <= LastCaptureSeconds)
			{
				return;
			}
			bHaveFrame = true;
			LastCaptureSeconds = Timing.CaptureSeconds;
			if (const TSharedPtr<UE::RealtimeRecorder::IVideoFrameReceiver, ESPMode::ThreadSafe> Pinned = Downstream.Pin())
			{
				UE::RealtimeRecorder::FFrameTiming Paced = Timing;
				Paced.SampleSeconds = Timing.CaptureSeconds;
				Pinned->OnSourceFrame_RenderThread(Source, Region, Paced);
			}
		}

	private:
		TWeakPtr<UE::RealtimeRecorder::IVideoFrameReceiver, ESPMode::ThreadSafe> Downstream;
		const double Interval;
		double NextDueSeconds = 0.0;
		double LastCaptureSeconds = 0.0;
		bool bHaveFrame = false;
	};

	/**
	 * A viewport producer recorded at the toolset's FrameRate, which can be fractional or below 1 fps, or 0 for every
	 * source frame: the recording takes the frames it is given with ETimingMode::Provided.
	 */
	class FPacedProducer final : public UE::RealtimeRecorder::IVideoProducer
	{
	public:
		FPacedProducer(const TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>& InInner, float FrameRate)
			: Inner(InInner)
			, Interval(FrameRate > 0.f ? 1.0 / FrameRate : 0.0)
		{
		}

		virtual bool Start(const TSharedRef<UE::RealtimeRecorder::IVideoFrameReceiver, ESPMode::ThreadSafe>& Receiver, FString& OutError) override
		{
			Pacing = MakeShared<FPacingReceiver, ESPMode::ThreadSafe>(Receiver, Interval);
			return Inner->Start(Pacing.ToSharedRef(), OutError);
		}

		virtual void Stop() override
		{
			Inner->Stop();
		}

		virtual FIntPoint GetSourceSize() const override
		{
			return Inner->GetSourceSize();
		}

		virtual bool IsSourceAlive() const override
		{
			return Inner->IsSourceAlive();
		}

		virtual FString GetDescription() const override
		{
			return Inner->GetDescription();
		}

	private:
		TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> Inner;
		TSharedPtr<FPacingReceiver, ESPMode::ThreadSafe> Pacing;
		const double Interval;
	};
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
}

namespace UE::SceneCaptureToolset::Recording
{
#if WITH_SCENECAPTURE_REALTIME_RECORDER
	/** One active recording: watches for the toolset's own stop conditions each tick and settles waiters once. */
	class FViewportRecordingRequest final : public UE::MediaToolsetVideo::FMediaRequest, public TSharedFromThis<FViewportRecordingRequest>
	{
	public:
		struct FParams
		{
			FGuid RecordingId;
			FSceneCaptureRecordingOptions Options;
			TOptional<FSceneCaptureWorldInfo> WorldInfo;
			FRecorderHooks Hooks;
			TUniquePtr<IRecordingFrameSource> Source;
			FIntPoint OutputSize = FIntPoint::ZeroValue;
			FString FilesystemPath;
			ESceneCaptureRecordingStopReason LimitReason = ESceneCaptureRecordingStopReason::DurationLimit;
			TArray<FString> Warnings;
		};

		FViewportRecordingRequest(FSceneCaptureRecorder& InOwner, FParams&& Params, const TSharedRef<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe>& InRecording)
			: Owner(InOwner)
			, RecordingId(MoveTemp(Params.RecordingId))
			, SourceKind(Params.Options.Source)
			, World(Params.Options.World)
			, WorldInfo(MoveTemp(Params.WorldInfo))
			, Hooks(MoveTemp(Params.Hooks))
			, Source(MoveTemp(Params.Source))
			, OutputSize(Params.OutputSize)
			, FilesystemPath(MoveTemp(Params.FilesystemPath))
			, LimitReason(Params.LimitReason)
			, Warnings(MoveTemp(Params.Warnings))
			, Recording(InRecording)
			, ViewportName(Source->GetViewportName())
			, StartTime(Hooks.Now())
		{
			// Keep only the weak world reference after PIE tears down.
			if (WorldInfo.IsSet())
			{
				WorldInfo->World = nullptr;
			}
		}

		const FGuid& GetRecordingId() const
		{
			return RecordingId;
		}

		FSceneCaptureRecordingStatus GetStatus() const
		{
			FSceneCaptureRecordingStatus Status;
			Status.RecordingId = RecordingId;
			Status.Source = SourceKind;
			Status.ViewportName = ViewportName;
			Status.bActive = bCapturing;
			Status.bFinalizing = !bCapturing && !bSettled;
			Status.Width = OutputSize.X;
			Status.Height = OutputSize.Y;
			Status.ElapsedSeconds = bCapturing ? Hooks.Now() - StartTime : StoppedElapsedSeconds;
			Status.StopReason = bUserCancel ? ESceneCaptureRecordingStopReason::CanceledByUser : PendingStop.Get(ESceneCaptureRecordingStopReason::Requested);
			return Status;
		}

		void AddWaiter(UToolCallAsyncResultSceneCaptureRecording* Result)
		{
			Waiters.Emplace(Result);
		}

		/** A RecordViewport call: canceling it stops the recording, which is still kept. */
		void WatchCallCancellation(UToolCallAsyncResultSceneCaptureRecording* Result)
		{
			CallResult = Result;
		}

		/** Ends capture with Reason, unless it has already ended. The first reason recorded is the one reported. */
		void RequestStop(ESceneCaptureRecordingStopReason Reason)
		{
			if (bCapturing && !PendingStop.IsSet())
			{
				PendingStop = Reason;
			}
		}

		void CancelByUser()
		{
			bUserCancel = true;
		}

		UE::RealtimeRecorder::ERecordingState GetRecorderState() const
		{
			return Recording ? Recording->GetState() : UE::RealtimeRecorder::ERecordingState::Discarded;
		}

		const IRecordingFrameSource* GetSource() const
		{
			return Source.Get();
		}

		/** Shows the human that this recording is live, until it settles. */
		void ShowIndicator()
		{
			Indicator = MakeUnique<FRecordingIndicator>(*Source, RecordingId);
			Indicator->Update(GetStatus(), 0.f);
		}

		virtual bool Tick() override
		{
			check(IsInGameThread());
			if (bSettled)
			{
				return false;
			}
			AdvanceCapture();
			if (!FinishedResult.IsSet())
			{
				UpdateIndicator();
				return true;
			}
			Settle();
			return false;
		}

		/** Finalizes now, keeping what was captured, while rendering is still alive. */
		void FinishForEngineExit()
		{
			check(IsInGameThread());
			if (bSettled)
			{
				return;
			}
			RequestStop(ESceneCaptureRecordingStopReason::Requested);
			const bool bDiscard = bUserCancel;
			StopCapture();
			// Its window and overlays are Slate's, which is gone by the time the module shuts down.
			Indicator.Reset();
			FinishedResult = bDiscard ? Recording->DiscardAndWait() : Recording->StopAndWait(ToRecorderStopReason(PendingStop.GetValue()));
			Settle();
		}

		/**
		 * FMediaRequestTracker calls this on the game thread only. A completion listener that shuts the recorder down
		 * reaches it after Settle, while the tracker still lists this request.
		 */
		virtual void Cancel() override
		{
			if (bSettled)
			{
				return;
			}
			RequestStop(ESceneCaptureRecordingStopReason::Requested);
		}

		virtual void Drain() override
		{
			check(IsInGameThread());
			if (bSettled || !Recording)
			{
				return;
			}
			bDrained = true;
			StopCapture();
			FinishedResult = Recording->DiscardAndWait();
			Settle();
		}

	private:
		void UpdateIndicator()
		{
			if (!Indicator || !Recording)
			{
				return;
			}
			const UE::RealtimeRecorder::FRecordingProgress Progress = Recording->GetProgress();
			const float FinalizeFraction = Progress.Counters.FramesAccepted > 0
				? static_cast<float>(Progress.Counters.FramesWritten) / Progress.Counters.FramesAccepted : 0.f;
			Indicator->Update(GetStatus(), FinalizeFraction);
		}

		/** The recording's completion lands here, on the game thread; the next tick settles. */
		UE::RealtimeRecorder::FRealtimeRecording::FOnFinished MakeOnFinished()
		{
			return [WeakThis = AsWeak()](const UE::RealtimeRecorder::FRecordingResult& Result)
			{
				if (const TSharedPtr<FViewportRecordingRequest> This = WeakThis.Pin())
				{
					This->FinishedResult = Result;
				}
			};
		}

		void AdvanceCapture()
		{
			if (bUserCancel && !bDiscardRequested)
			{
				// Wins while finalizing too: the recording is the user's to refuse until its outcome is delivered.
				bDiscardRequested = true;
				StopCapture();
				Recording->Discard(MakeOnFinished());
				return;
			}
			if (!bCapturing)
			{
				return;
			}
			Source->Tick();
			Source->CollectWarnings(Warnings);
			if (!PendingStop.IsSet())
			{
				UToolCallAsyncResultSceneCaptureRecording* const Call = CallResult.Get();
				if (Call && UE::MediaToolsetVideo::CanTouchResultObject() && Call->IsCanceled())
				{
					PendingStop = ESceneCaptureRecordingStopReason::Requested;
				}
			}
			if (!PendingStop.IsSet() && !Source->IsAlive())
			{
				PendingStop = ESceneCaptureRecordingStopReason::ViewportClosed;
			}
			// The recorder ends recordings on its own at the duration limit, when the viewport closes and when disk runs low.
			const UE::RealtimeRecorder::FRecordingProgress Progress = Recording->GetProgress();
			const bool bRecorderStopped = Progress.State != UE::RealtimeRecorder::ERecordingState::Opening
				&& Progress.State != UE::RealtimeRecorder::ERecordingState::Recording;
			if (bRecorderStopped && !PendingStop.IsSet())
			{
				PendingStop = ToToolsetStopReason(Progress.StopReason, LimitReason);
			}
			if (PendingStop.IsSet())
			{
				StopCapture();
				// After an auto-stop this only adds the callback; the recorder keeps its own reason.
				Recording->Stop(ToRecorderStopReason(PendingStop.GetValue()), MakeOnFinished());
			}
		}

		void StopCapture()
		{
			if (!bCapturing)
			{
				return;
			}
			bCapturing = false;
			StoppedElapsedSeconds = Hooks.Now() - StartTime;
			Source->CollectWarnings(Warnings);
			Source->Stop();
		}

		/** Builds the outcome, hands it to the recorder, then completes every waiter exactly once. */
		void Settle()
		{
			check(!bSettled);
			check(FinishedResult.IsSet());
			bSettled = true;
			bCapturing = false;
			// The recording has finished writing; a .partial it left is deleted below or kept as the outcome reports.
			DeletePartialRecordingOwner(FilesystemPath);
			const UE::RealtimeRecorder::FRecordingResult& Outcome = FinishedResult.GetValue();

			FSceneCaptureRecorder::FFinishedRecording Finished;
			Finished.WorldObject = World;
			FSceneCaptureRecordingStatus& Status = Finished.Status;
			Status.RecordingId = RecordingId;
			Status.Source = SourceKind;
			Status.ViewportName = ViewportName;
			Status.Width = OutputSize.X;
			Status.Height = OutputSize.Y;
			Status.ElapsedSeconds = StoppedElapsedSeconds;
			Status.StopReason = ESceneCaptureRecordingStopReason::Error;

			UE::RealtimeRecorder::ERecordingState State = Outcome.State;
			FString KeptFileError;
			const bool bLeftFile = State == UE::RealtimeRecorder::ERecordingState::Finalized || State == UE::RealtimeRecorder::ERecordingState::Failed;
			const bool bZeroFrames = bLeftFile && Outcome.Counters.FramesWritten == 0;
			const bool bDeletePartial = bUserCancel || bZeroFrames;
			// A Cancel that arrived after the recorder had begun finalizing still wins until the outcome is delivered, even
			// over a finalize that failed and left its .partial; a 0-frame file is also cleaned up, while a failed finalize
			// that already wrote frames keeps its recoverable .partial.
			if (bDeletePartial || State == UE::RealtimeRecorder::ERecordingState::Failed)
			{
				const FString PartialPath = FilesystemPath + TEXT(".partial");
				if (!IFileManager::Get().Delete(*FilesystemPath, false, true, true) && IFileManager::Get().FileExists(*FilesystemPath))
				{
					KeptFileError = FString::Printf(TEXT("The file %s could not be deleted and is still on disk."), *FilesystemPath);
				}
				if (bDeletePartial && !IFileManager::Get().Delete(*PartialPath, false, true, true) && IFileManager::Get().FileExists(*PartialPath))
				{
					KeptFileError = FString::Printf(TEXT("The file %s could not be deleted and is still on disk."), *PartialPath);
				}
				State = bUserCancel ? UE::RealtimeRecorder::ERecordingState::Discarded : UE::RealtimeRecorder::ERecordingState::Failed;
			}

			switch (State)
			{
			case UE::RealtimeRecorder::ERecordingState::Finalized:
				Status.Result = BuildResult(Outcome);
				Status.StopReason = Status.Result->StopReason;
				break;
			case UE::RealtimeRecorder::ERecordingState::Discarded:
				if (bUserCancel && !bDrained)
				{
					Status.StopReason = ESceneCaptureRecordingStopReason::CanceledByUser;
				}
				if (!KeptFileError.IsEmpty())
				{
					Status.Error = Status.StopReason == ESceneCaptureRecordingStopReason::CanceledByUser
						? FString::Printf(TEXT("The user canceled this recording, but it was not discarded. %s Ask the user before recording again."), *KeptFileError)
						: KeptFileError;
				}
				else if (bDrained)
				{
					Status.Error = ShutdownError;
				}
				else if (bUserCancel)
				{
					Status.Error = CanceledByUserError;
				}
				else
				{
					Status.Error = TEXT("The recording was discarded before it was saved.");
				}
				break;
			case UE::RealtimeRecorder::ERecordingState::Failed:
			{
				// A recording with no frames and no encoder error names the viewport; any other error is the cause.
				const bool bNoFramesOutcome = Outcome.Counters.FramesWritten == 0 && Outcome.Counters.EncoderErrors == 0
					&& (Outcome.Error.IsEmpty() || Outcome.Error.Contains(TEXT("no frame was encoded")));
				if (bNoFramesOutcome)
				{
					Status.Error = KeptFileError.IsEmpty() ? FString(ZeroFramesError) : KeptFileError;
				}
				else
				{
					Status.Error = FString::Printf(TEXT("The recording could not be saved: %s"), *Outcome.Error);
					const FString PartialPath = FilesystemPath + TEXT(".partial");
					if (IFileManager::Get().FileExists(*PartialPath))
					{
						Status.Error += FString::Printf(TEXT(" A partial recording was kept at %s."), *PartialPath);
					}
				}
				break;
			}
			default:
				checkNoEntry();
				Status.Error = TEXT("The recording ended before its file settled.");
				break;
			}

			// Before the source, which it holds by reference.
			Indicator.Reset();
			Source.Reset();
			Recording.Reset();
			TArray<TStrongObjectPtr<UToolCallAsyncResultSceneCaptureRecording>> SettledWaiters = MoveTemp(Waiters);
			Waiters.Reset();

			// Stored before any waiter completes, so a listener that calls Stop or List sees the outcome. Copied,
			// since a listener may also reset the recorder's storage.
			const FSceneCaptureRecorder::FFinishedRecording Stored = Finished;
			Owner.OnRecordingSettled(*this, MoveTemp(Finished));
			if (!UE::MediaToolsetVideo::CanTouchResultObject())
			{
				return;
			}
			for (const TStrongObjectPtr<UToolCallAsyncResultSceneCaptureRecording>& Waiter : SettledWaiters)
			{
				FSceneCaptureRecorder::CompleteFromFinished(Stored, Waiter.Get());
			}
		}

		FSceneCaptureRecordingResult BuildResult(const UE::RealtimeRecorder::FRecordingResult& Outcome)
		{
			FSceneCaptureRecordingResult Result;
			Result.RecordingId = RecordingId;
			Result.FilePath = ToVirtualPath(FilesystemPath);
			Result.FilesystemPath = FilesystemPath;
			Result.ViewportName = ViewportName;
			const FIntPoint Dimensions = Outcome.EncodeSize.X > 0 ? Outcome.EncodeSize : OutputSize;
			Result.Width = Dimensions.X;
			Result.Height = Dimensions.Y;
			Result.FrameCount = static_cast<int32>(Outcome.Counters.FramesWritten);
			Result.DroppedFrameCount = static_cast<int32>(Outcome.Counters.FramesDropped);
			Result.DurationSeconds = FMath::Max(0.0, Outcome.DurationSeconds);
			Result.AchievedFrameRate = Result.DurationSeconds > 0.0 ? Result.FrameCount / Result.DurationSeconds : 0.0;
			const ESceneCaptureRecordingStopReason OutcomeReason = ToToolsetStopReason(Outcome.StopReason, LimitReason);
			const bool bOutcomeAutoStopped = Outcome.StopReason != UE::RealtimeRecorder::EStopReason::None
				&& Outcome.StopReason != UE::RealtimeRecorder::EStopReason::Requested;
			Result.StopReason = bOutcomeAutoStopped ? OutcomeReason : PendingStop.Get(OutcomeReason);
			Result.World = WorldInfo;
			Result.Warnings = MoveTemp(Warnings);
			Result.Warnings.Append(Outcome.Warnings);
			if (Result.DroppedFrameCount > 0)
			{
				Result.Warnings.Add(FString::Printf(TEXT("%d frame(s) were dropped because encoding fell behind; lower MaxResolution or FrameRate."),
					Result.DroppedFrameCount));
			}
			if (Outcome.Counters.EncoderErrors > 0)
			{
				Result.DroppedFrameCount += static_cast<int32>(Outcome.Counters.EncoderErrors);
				Result.Warnings.Add(FString::Printf(TEXT("The encoder refused %lld frame(s), which are missing from the file."), Outcome.Counters.EncoderErrors));
			}

			const int32 BudgetMB = FMath::Max(0, CVarRecordingsDiskBudgetMB.GetValueOnGameThread());
			TArray<FString> ProtectedPaths;
			ProtectedPaths.Reserve(Owner.ActiveRequests.Num());
			for (const TSharedPtr<FViewportRecordingRequest>& Active : Owner.ActiveRequests)
			{
				if (Active.IsValid() && Active.Get() != this)
				{
					ProtectedPaths.Add(Active->FilesystemPath);
				}
			}
			const FRetentionOutcome Retention = PruneRecordings(FPaths::GetPath(FilesystemPath), static_cast<int64>(BudgetMB) * BytesPerMB, FilesystemPath, ProtectedPaths);
			for (const FString& Deleted : Retention.DeletedFiles)
			{
				Result.Warnings.Add(FString::Printf(TEXT("Deleted older recording %s to stay under r.SceneCaptureToolset.RecordingsDiskBudgetMB."), *ToVirtualPath(Deleted)));
			}
			if (Retention.bKeptFileExceedsBudget)
			{
				Result.Warnings.Add(FString::Printf(TEXT("This recording alone exceeds the r.SceneCaptureToolset.RecordingsDiskBudgetMB budget of %d MB; it was kept anyway."), BudgetMB));
			}
			return Result;
		}

		FSceneCaptureRecorder& Owner;
		const FGuid RecordingId;
		const ESceneCaptureRecordingSource SourceKind;
		const TWeakObjectPtr<UWorld> World;
		TOptional<FSceneCaptureWorldInfo> WorldInfo;
		const FRecorderHooks Hooks;
		TUniquePtr<IRecordingFrameSource> Source;
		/** Null when the hooks hide it. Holds Source by reference, so it is destroyed first. */
		TUniquePtr<FRecordingIndicator> Indicator;
		const FIntPoint OutputSize;
		const FString FilesystemPath;
		const ESceneCaptureRecordingStopReason LimitReason;
		TArray<FString> Warnings;
		TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording;
		/** Read from Source at Start, since Source is destroyed before the outcome is built. */
		const FString ViewportName;

		const double StartTime;
		double StoppedElapsedSeconds = 0.0;

		TArray<TStrongObjectPtr<UToolCallAsyncResultSceneCaptureRecording>> Waiters;
		TWeakObjectPtr<UToolCallAsyncResultSceneCaptureRecording> CallResult;
		TOptional<UE::RealtimeRecorder::FRecordingResult> FinishedResult;

		bool bUserCancel = false;
		TOptional<ESceneCaptureRecordingStopReason> PendingStop;
		bool bCapturing = true;
		bool bDiscardRequested = false;
		bool bSettled = false;
		bool bDrained = false;
	};
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	FString MakeRecordingFileName(const FDateTime& Time, const FGuid& RecordingId)
	{
		return FString::Printf(TEXT("Viewport_%s_%s.mp4"), *Time.ToString(TEXT("%Y%m%d-%H%M%S")), *RecordingId.ToString(EGuidFormats::Base36Encoded));
	}

	FSceneCaptureRecorder::FSceneCaptureRecorder()
		: Tracker(TEXT("SceneCaptureToolset"))
	{
	}

	FSceneCaptureRecorder& FSceneCaptureRecorder::Get()
	{
		static FSceneCaptureRecorder Recorder;
		return Recorder;
	}

	void FSceneCaptureRecorder::Initialize()
	{
		SweepStalePartialRecordings(GetHooks().RecordingsDirectory);
		Tracker.Initialize();
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		EnginePreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FSceneCaptureRecorder::HandleEnginePreExit);
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

	void FSceneCaptureRecorder::Shutdown()
	{
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		FCoreDelegates::OnEnginePreExit.Remove(EnginePreExitHandle);
		EnginePreExitHandle.Reset();
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
		// Finalizes active recordings within the tracker's timeout, or discards them past that.
		Tracker.Shutdown();
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		ActiveRequests.Reset();
		RemoveCPUThrottlingOptOut();
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

#if WITH_SCENECAPTURE_REALTIME_RECORDER
	void FSceneCaptureRecorder::HandleEnginePreExit()
	{
		// Module shutdown runs after the render thread and RHI are gone, too late to finish a GPU recording.
		const TArray<TSharedPtr<FViewportRecordingRequest>> Requests = ActiveRequests;
		for (const TSharedPtr<FViewportRecordingRequest>& Request : Requests)
		{
			Request->FinishForEngineExit();
		}
		RemoveCPUThrottlingOptOut();
	}

	void FSceneCaptureRecorder::AddCPUThrottlingOptOut()
	{
#if WITH_EDITOR
		if (GEditor && !CPUThrottlingOptOutHandle.IsValid())
		{
			CPUThrottlingOptOutHandle = GEditor->ShouldDisableCPUThrottlingDelegates.Add_GetRef(
				UEditorEngine::FShouldDisableCPUThrottling::CreateLambda([]()
				{
					return true;
				})).GetHandle();
		}
#endif
	}

	void FSceneCaptureRecorder::RemoveCPUThrottlingOptOut()
	{
#if WITH_EDITOR
		if (CPUThrottlingOptOutHandle.IsValid() && GEditor)
		{
			const int32 Index = GEditor->ShouldDisableCPUThrottlingDelegates.IndexOfByPredicate(
				[this](const UEditorEngine::FShouldDisableCPUThrottling& Delegate)
				{
					return Delegate.GetHandle() == CPUThrottlingOptOutHandle;
				});
			if (Index != INDEX_NONE)
			{
				GEditor->ShouldDisableCPUThrottlingDelegates.RemoveAtSwap(Index);
			}
		}
		CPUThrottlingOptOutHandle.Reset();
#endif
	}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

	FRecorderHooks FSceneCaptureRecorder::GetHooks() const
	{
		FRecorderHooks Hooks = MakeDefaultHooks();
		if (HooksOverride.IsSet())
		{
			const FRecorderHooks& Override = HooksOverride.GetValue();
			if (Override.Now)
			{
				Hooks.Now = Override.Now;
			}
			if (Override.FreeDiskBytes)
			{
				Hooks.FreeDiskBytes = Override.FreeDiskBytes;
			}
			if (Override.CreateSource)
			{
				Hooks.CreateSource = Override.CreateSource;
			}
			if (Override.FindWorldInfo)
			{
				Hooks.FindWorldInfo = Override.FindWorldInfo;
			}
			if (!Override.RecordingsDirectory.IsEmpty())
			{
				Hooks.RecordingsDirectory = Override.RecordingsDirectory;
			}
			Hooks.bShowIndicator = Override.bShowIndicator;
		}
		return Hooks;
	}

#if WITH_SCENECAPTURE_REALTIME_RECORDER
	TSharedPtr<FViewportRecordingRequest> FSceneCaptureRecorder::FindActive(const FGuid& RecordingId) const
	{
		const TSharedPtr<FViewportRecordingRequest>* Found = ActiveRequests.FindByPredicate([&RecordingId](const TSharedPtr<FViewportRecordingRequest>& Request)
		{
			return Request->GetRecordingId() == RecordingId;
		});
		return Found ? *Found : nullptr;
	}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

	bool FSceneCaptureRecorder::Start(const FSceneCaptureRecordingOptions& Options, TOptional<double> RequestedDurationSeconds, FSceneCaptureRecordingStatus& OutStatus, FString& OutError)
	{
		check(IsInGameThread());
		OutStatus = FSceneCaptureRecordingStatus();

		if (!Tracker.IsAcceptingRequests())
		{
			OutError = TEXT("Viewport recording is unavailable while the SceneCaptureToolset module is not running.");
			return false;
		}
#if !WITH_SCENECAPTURE_REALTIME_RECORDER
		OutError = TEXT("Viewport recording needs the Realtime Recorder, which this target does not build.");
		return false;
#else
		URealtimeRecorderSubsystem* const RecorderSubsystem = GEngine ? GEngine->GetEngineSubsystem<URealtimeRecorderSubsystem>() : nullptr;
		if (!RecorderSubsystem)
		{
			OutError = TEXT("Viewport recording needs the Realtime Recorder engine subsystem, which is not running.");
			return false;
		}

		if (Options.CapturePoint == ESceneCaptureRecordingCapturePoint::Rendered && Options.Source != ESceneCaptureRecordingSource::GameViewport)
		{
			OutError = TEXT("CapturePoint Rendered requires a GameViewport source. Use Presented for an editor viewport.");
			return false;
		}
		if (Options.MaxResolution <= 0)
		{
			OutError = FString::Printf(TEXT("MaxResolution must be greater than zero; got %d."), Options.MaxResolution);
			return false;
		}
		if (!FMath::IsFinite(Options.FrameRate) || Options.FrameRate < 0.f)
		{
			OutError = FString::Printf(TEXT("FrameRate must be a finite number, zero or greater; got %g. Use 0 for the highest available capture rate."),
				Options.FrameRate);
			return false;
		}
#if !WITH_EDITOR
		if (Options.ViewportId.IsValid())
		{
			OutError = FString::Printf(TEXT("ViewportId '%s' names an editor viewport, and this is not an editor build. Leave ViewportId unset."),
				*Options.ViewportId.ToString(EGuidFormats::DigitsWithHyphens));
			return false;
		}
#endif
		const TCHAR* DurationField = RequestedDurationSeconds.IsSet() ? TEXT("DurationSeconds") : TEXT("MaxDurationSeconds");
		const double RequestedLimit = RequestedDurationSeconds.Get(Options.MaxDurationSeconds);
		if (!FMath::IsFinite(RequestedLimit) || RequestedLimit <= 0.0)
		{
			OutError = FString::Printf(TEXT("%s must be a finite number greater than zero; got %g."), DurationField, RequestedLimit);
			return false;
		}

		TArray<FString> Warnings;
		const double MaxSeconds = FMath::Max(0.f, CVarMaxRecordingSeconds.GetValueOnGameThread());
		double LimitSeconds = RequestedLimit;
		if (MaxSeconds > 0.0 && RequestedLimit > MaxSeconds)
		{
			LimitSeconds = MaxSeconds;
			Warnings.Add(FString::Printf(TEXT("%s %g clamped to %g by r.SceneCaptureToolset.MaxRecordingSeconds."), DurationField, RequestedLimit, MaxSeconds));
		}
		if (Options.bCaptureAudio && Options.FrameRate > static_cast<float>(MaxNominalFrameRate))
		{
			Warnings.Add(FString::Printf(TEXT("FrameRate %g exceeds the %d fps limit for recordings with audio and was clamped."), Options.FrameRate, MaxNominalFrameRate));
		}

		FRecorderHooks Hooks = GetHooks();
		IFileManager::Get().MakeDirectory(*Hooks.RecordingsDirectory, true);
		const TOptional<uint64> FreeBytes = Hooks.FreeDiskBytes(Hooks.RecordingsDirectory);
		if (FreeBytes.IsSet() && FreeBytes.GetValue() < GetFreeDiskFloorBytes())
		{
			OutError = FString::Printf(TEXT("Free disk space on the volume holding %s is %llu MB, below the r.SceneCaptureToolset.RecordingMinFreeDiskMB floor of %d MB. Free some space before recording."),
				*Hooks.RecordingsDirectory, static_cast<unsigned long long>(FreeBytes.GetValue() / BytesPerMB), CVarRecordingMinFreeDiskMB.GetValueOnGameThread());
			return false;
		}

		FIntPoint OutputSize = FIntPoint::ZeroValue;
		FString SourceError;
		TUniquePtr<IRecordingFrameSource> Source = Hooks.CreateSource(Options, OutputSize, SourceError);
		if (!Source)
		{
			OutError = SourceError;
			return false;
		}
		if (OutputSize.X < 2 || OutputSize.Y < 2)
		{
			OutError = FString::Printf(TEXT("The output size %dx%d is too small to encode; recordings need at least 2x2 pixels. Raise MaxResolution or enlarge the viewport."),
				OutputSize.X, OutputSize.Y);
			return false;
		}

		FViewportRecordingRequest::FParams Params;
		Params.RecordingId = FGuid::NewGuid();
		Params.FilesystemPath = FPaths::Combine(Hooks.RecordingsDirectory, MakeRecordingFileName(FDateTime::Now(), Params.RecordingId));
		Params.Options = Options;
		if (Options.Source == ESceneCaptureRecordingSource::GameViewport)
		{
			Params.WorldInfo = Hooks.FindWorldInfo(Options.World);
		}
		Params.LimitReason = RequestedDurationSeconds.IsSet() ? ESceneCaptureRecordingStopReason::Requested : ESceneCaptureRecordingStopReason::DurationLimit;
		Params.Warnings = MoveTemp(Warnings);

		UE::RealtimeRecorder::FRecordingSettings Settings;
		Settings.FrameRate = GetNominalFrameRate(Options);
		Settings.VideoBitrateKbps = FMath::Clamp(CVarRecordingBitrateKbps.GetValueOnGameThread(), 500, 200000);
		Settings.VideoCodec = UE::RealtimeRecorder::EVideoCodec::H264;
		// Only video-only rates outside the recorder's integer range need custom pacing.
		Settings.TimingMode = !Options.bCaptureAudio && Options.FrameRate != Settings.FrameRate
			? UE::RealtimeRecorder::ETimingMode::Provided : UE::RealtimeRecorder::ETimingMode::WallClock;
		Settings.EncodeSize = OutputSize;
		Settings.MaxDurationSeconds = LimitSeconds;
		Settings.MinFreeDiskBytes = GetFreeDiskFloorBytes();

		// Before the sink creates the .partial, so another editor's startup sweep never sees it unowned.
		if (!WritePartialRecordingOwner(Params.FilesystemPath, GetCurrentPartialRecordingOwner()))
		{
			UE_LOGF(LogSceneCaptureToolset, Warning, "Could not write %ls; another editor may treat the recording as abandoned once it is 10 minutes old.",
				*GetPartialRecordingOwnerPath(Params.FilesystemPath));
		}

		UE::RealtimeRecorder::EVideoEncoderOpenFailure EncoderFailure = UE::RealtimeRecorder::EVideoEncoderOpenFailure::None;
		const auto StartWith = [RecorderSubsystem, &Source, &Options, &Params, &Settings, &EncoderFailure](FString& OutRecorderError)
		{
			TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> Producer = Source->GetProducer();
			TSharedPtr<UE::RealtimeRecorder::IAudioProducer, ESPMode::ThreadSafe> AudioProducer;
			if (Options.bCaptureAudio)
			{
				UWorld* AudioWorld = Options.Source == ESceneCaptureRecordingSource::GameViewport ? Options.World.Get() : nullptr;
				AudioProducer = UE::RealtimeRecorder::MakeSubmixAudioProducer(AudioWorld, Options.AudioSubmix.Get());
			}
			else if (Settings.TimingMode == UE::RealtimeRecorder::ETimingMode::Provided)
			{
				Producer = MakeShared<FPacedProducer, ESPMode::ThreadSafe>(Producer, Options.FrameRate);
			}
			TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks;
			Sinks.Add(UE::RealtimeRecorder::MakeMp4Sink(Params.FilesystemPath));
			const FRealtimeRecordingHandle Handle = RecorderSubsystem->StartRecording(Producer, AudioProducer, MoveTemp(Sinks), Settings, OutRecorderError, &EncoderFailure);
			return RecorderSubsystem->FindRecording(Handle);
		};
		FString RecorderError;
		TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording = StartWith(RecorderError);
		// Only for want of a hardware H.264 session; other failures (shutting down, no thread, bad settings) would fail VP9 too.
		if (!Recording.IsValid() && EncoderFailure == UE::RealtimeRecorder::EVideoEncoderOpenFailure::NoHardwareH264)
		{
			// Without a free hardware H.264 session (no hardware encoder, or one session at a time where sessions share a
			// context, as on Linux), the toolset still records, as its ffmpeg H.264 backend used to: VP9 on the CPU, same file.
			const FString HardwareError = MoveTemp(RecorderError);
			Settings.VideoCodec = UE::RealtimeRecorder::EVideoCodec::VP9;
			Recording = StartWith(RecorderError);
			if (Recording.IsValid())
			{
				Params.Warnings.Add(FString::Printf(TEXT("No hardware H.264 encoder session was available (%s); this recording is VP9, encoded on the CPU, and may drop frames at large sizes."),
					*HardwareError));
			}
			else
			{
				RecorderError = FString::Printf(TEXT("%s; the VP9 CPU fallback did not start either: %s"), *HardwareError, *RecorderError);
			}
		}
		if (!Recording.IsValid())
		{
			DeletePartialRecordingOwner(Params.FilesystemPath);
			OutError = FString::Printf(TEXT("Viewport recording could not start: %s"), *RecorderError);
			return false;
		}
		Params.Hooks = MoveTemp(Hooks);
		const bool bShowIndicator = Params.Hooks.bShowIndicator;
		Params.Source = MoveTemp(Source);
		Params.OutputSize = OutputSize;

		const TSharedRef<FViewportRecordingRequest> Request = MakeShared<FViewportRecordingRequest>(*this, MoveTemp(Params), Recording.ToSharedRef());
		Tracker.AddRequest(Request);
		ActiveRequests.Add(Request);
		AddCPUThrottlingOptOut();
		if (bShowIndicator)
		{
			Request->ShowIndicator();
		}
		OutStatus = Request->GetStatus();
		return true;
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

	void FSceneCaptureRecorder::Stop(const FGuid& RecordingId, UToolCallAsyncResultSceneCaptureRecording* Result)
	{
		check(IsInGameThread());
		if (!Result)
		{
			return;
		}
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		if (const TSharedPtr<FViewportRecordingRequest> Active = FindActive(RecordingId))
		{
			Active->AddWaiter(Result);
			Active->RequestStop(ESceneCaptureRecordingStopReason::Requested);
			return;
		}
		for (const FFinishedRecording& Finished : FinishedRecordings)
		{
			if (Finished.Status.RecordingId == RecordingId)
			{
				CompleteFromFinished(Finished, Result);
				return;
			}
		}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
		Result->SetError(FString::Printf(TEXT("No viewport recording has the id '%s'. ListViewportRecordings lists this session's recordings and their ids."),
			*RecordingId.ToString(EGuidFormats::DigitsWithHyphens)));
	}

	void FSceneCaptureRecorder::Record(const FSceneCaptureRecordingOptions& Options, float DurationSeconds, UToolCallAsyncResultSceneCaptureRecording* Result)
	{
		check(IsInGameThread());
		if (!Result)
		{
			return;
		}
		FSceneCaptureRecordingStatus Status;
		FString Error;
		if (!Start(Options, static_cast<double>(DurationSeconds), Status, Error))
		{
			Result->SetError(FString::Printf(TEXT("RecordViewport: %s"), *Error));
			return;
		}
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		const TSharedPtr<FViewportRecordingRequest> Active = FindActive(Status.RecordingId);
		Active->AddWaiter(Result);
		Active->WatchCallCancellation(Result);
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

	TArray<FSceneCaptureRecordingStatus> FSceneCaptureRecorder::List() const
	{
		check(IsInGameThread());
		TArray<FSceneCaptureRecordingStatus> Statuses;
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		Statuses.Reserve(FinishedRecordings.Num() + ActiveRequests.Num());
		for (const FFinishedRecording& Finished : FinishedRecordings)
		{
			Statuses.Add(ResolveStatus(Finished));
		}
		for (const TSharedPtr<FViewportRecordingRequest>& Active : ActiveRequests)
		{
			Statuses.Add(Active->GetStatus());
		}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
		return Statuses;
	}

	void FSceneCaptureRecorder::StopFromUser(const FGuid& RecordingId)
	{
		check(IsInGameThread());
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		if (const TSharedPtr<FViewportRecordingRequest> Active = FindActive(RecordingId))
		{
			Active->RequestStop(ESceneCaptureRecordingStopReason::Requested);
		}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

	void FSceneCaptureRecorder::CancelFromUser(const FGuid& RecordingId)
	{
		check(IsInGameThread());
#if WITH_SCENECAPTURE_REALTIME_RECORDER
		if (const TSharedPtr<FViewportRecordingRequest> Active = FindActive(RecordingId))
		{
			Active->CancelByUser();
		}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

#if WITH_SCENECAPTURE_REALTIME_RECORDER
	void FSceneCaptureRecorder::StopFromUser()
	{
		check(IsInGameThread());
		for (const TSharedPtr<FViewportRecordingRequest>& Active : ActiveRequests)
		{
			Active->RequestStop(ESceneCaptureRecordingStopReason::Requested);
		}
	}

	void FSceneCaptureRecorder::CancelFromUser()
	{
		check(IsInGameThread());
		for (const TSharedPtr<FViewportRecordingRequest>& Active : ActiveRequests)
		{
			Active->CancelByUser();
		}
	}

	TOptional<FSceneCaptureRecordingStatus> FSceneCaptureRecorder::GetActiveStatus() const
	{
		check(IsInGameThread());
		if (!ActiveRequests.IsEmpty())
		{
			return ActiveRequests.Last()->GetStatus();
		}
		return {};
	}

	void FSceneCaptureRecorder::OnRecordingSettled(const FViewportRecordingRequest& Request, FFinishedRecording&& Finished)
	{
		FinishedRecordings.Add(MoveTemp(Finished));
		ActiveRequests.RemoveAll([&Request](const TSharedPtr<FViewportRecordingRequest>& Active)
		{
			return Active.Get() == &Request;
		});
		if (ActiveRequests.IsEmpty())
		{
			RemoveCPUThrottlingOptOut();
		}
	}

	FSceneCaptureRecordingStatus FSceneCaptureRecorder::ResolveStatus(const FFinishedRecording& Finished)
	{
		FSceneCaptureRecordingStatus Status = Finished.Status;
		// A caller can hold a returned status past PIE's end, and a strong reference to a PIE world then trips the
		// engine's leaked-world check.
		if (Status.Result.IsSet() && Status.Result->World.IsSet() && Status.Result->World->WorldType != EWorldType::PIE)
		{
			Status.Result->World->World = Finished.WorldObject.Get();
		}
		return Status;
	}

	void FSceneCaptureRecorder::CompleteFromFinished(const FFinishedRecording& Finished, UToolCallAsyncResultSceneCaptureRecording* Result)
	{
		FSceneCaptureRecordingStatus Status = ResolveStatus(Finished);
		if (Status.Result.IsSet())
		{
			Result->SetValue(MoveTemp(Status.Result.GetValue()));
		}
		else
		{
			Result->SetError(Status.Error);
		}
	}

#if WITH_DEV_AUTOMATION_TESTS
	void FSceneCaptureRecorder::SetHooksForTesting(TOptional<FRecorderHooks> Hooks)
	{
		check(IsInGameThread());
		HooksOverride = MoveTemp(Hooks);
	}

	void FSceneCaptureRecorder::ResetForTesting()
	{
		check(IsInGameThread());
		// Held so each request outlives the settle that unlists it.
		const TArray<TSharedPtr<FViewportRecordingRequest>> Requests = ActiveRequests;
		for (const TSharedPtr<FViewportRecordingRequest>& Request : Requests)
		{
			Request->Drain();
		}
		FinishedRecordings.Reset();
	}

	void FSceneCaptureRecorder::HandleEnginePreExitForTesting()
	{
		check(IsInGameThread());
		HandleEnginePreExit();
	}

	bool FSceneCaptureRecorder::IsCPUThrottlingOptOutRegisteredForTesting() const
	{
#if WITH_EDITOR
		return GEditor && CPUThrottlingOptOutHandle.IsValid()
			&& GEditor->ShouldDisableCPUThrottlingDelegates.ContainsByPredicate([this](const UEditorEngine::FShouldDisableCPUThrottling& Delegate)
			{
				return Delegate.GetHandle() == CPUThrottlingOptOutHandle;
			});
#else
		return false;
#endif
	}

	TOptional<UE::RealtimeRecorder::ERecordingState> FSceneCaptureRecorder::GetActiveRecorderStateForTesting() const
	{
		check(IsInGameThread());
		if (!ActiveRequests.IsEmpty())
		{
			return ActiveRequests.Last()->GetRecorderState();
		}
		return {};
	}

	TArray<const IRecordingFrameSource*> FSceneCaptureRecorder::GetActiveSourcesForTesting() const
	{
		TArray<const IRecordingFrameSource*> Sources;
		for (const TSharedPtr<FViewportRecordingRequest>& Active : ActiveRequests)
		{
			if (const IRecordingFrameSource* const Source = Active->GetSource())
			{
				Sources.Add(Source);
			}
		}
		return Sources;
	}

	void FSceneCaptureRecorder::TickForTesting()
	{
		check(IsInGameThread());
		const TArray<TSharedPtr<FViewportRecordingRequest>> Requests = ActiveRequests;
		for (const TSharedPtr<FViewportRecordingRequest>& Request : Requests)
		{
			Request->Tick();
		}
	}
#endif
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
}
