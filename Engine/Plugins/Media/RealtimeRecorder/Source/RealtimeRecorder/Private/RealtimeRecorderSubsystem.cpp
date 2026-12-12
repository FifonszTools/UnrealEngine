// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RealtimeRecorderSubsystem.h"

#include "Async/Async.h"
#include "Blueprint/BlueprintExceptionInfo.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"
#include "RealtimeRecorderLog.h"
#include "RealtimeRecording.h"
#include "RecorderAudioProducer.h"
#include "RecorderOutputReservation.h"
#include "RecorderSink.h"
#include "RecorderVideoProducer.h"
#include "UObject/Package.h"
#include "UObject/Script.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(RealtimeRecorderSubsystem)

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		const TCHAR* const OwnedByCallerError = TEXT("[BadRequest] Another system started this recording with its own output; stop or cancel it there.");

		bool IsSameOutputPath(const FString& PathA, const FString& PathB)
		{
			FString FullA = FPaths::ConvertRelativePathToFull(PathA);
			FString FullB = FPaths::ConvertRelativePathToFull(PathB);
			FPaths::RemoveDuplicateSlashes(FullA);
			FPaths::RemoveDuplicateSlashes(FullB);
			return FPathViews::Equals(FullA, FullB);
		}

		/**
		 * UKismetSystemLibrary::RaiseScriptError only logs outside the editor; the exception delegate also reaches Python
		 * and the tool dispatcher in cooked builds.
		 */
		void RaiseRecorderError(const FString& Message)
		{
			if (FFrame* Stack = FFrame::GetThreadLocalTopStackFrame())
			{
				const FBlueprintExceptionInfo Exception(EBlueprintExceptionType::UserRaisedError, FText::FromString(Message));
				FBlueprintCoreDelegates::ThrowScriptException(Stack->Object, *Stack, Exception);
			}
			else
			{
				UE_LOGF(LogRealtimeRecorder, Error, "%ls", *Message);
			}
		}

		ERealtimeRecordingState ToScript(ERecordingState State)
		{
			switch (State)
			{
			case ERecordingState::Opening: return ERealtimeRecordingState::Opening;
			case ERecordingState::Recording: return ERealtimeRecordingState::Recording;
			case ERecordingState::Finalizing: return ERealtimeRecordingState::Finalizing;
			case ERecordingState::Finalized: return ERealtimeRecordingState::Finalized;
			case ERecordingState::Discarded: return ERealtimeRecordingState::Discarded;
			case ERecordingState::Failed: return ERealtimeRecordingState::Failed;
			}
			return ERealtimeRecordingState::Failed;
		}

		ERealtimeRecordingStopReason ToScript(EStopReason Reason)
		{
			switch (Reason)
			{
			case EStopReason::None: return ERealtimeRecordingStopReason::None;
			case EStopReason::Requested: return ERealtimeRecordingStopReason::Requested;
			case EStopReason::DurationLimit: return ERealtimeRecordingStopReason::DurationLimit;
			case EStopReason::ViewportClosed: return ERealtimeRecordingStopReason::ViewportClosed;
			case EStopReason::DiskSpace: return ERealtimeRecordingStopReason::DiskSpace;
			case EStopReason::Error: return ERealtimeRecordingStopReason::Error;
			case EStopReason::Shutdown: return ERealtimeRecordingStopReason::Shutdown;
			}
			return ERealtimeRecordingStopReason::None;
		}

		FRealtimeRecordingResult ToScript(const FRecordingResult& In, FGuid Id)
		{
			FRealtimeRecordingResult Out;
			Out.Handle.Id = Id;
			Out.FilePath = In.FilePath;
			Out.State = ToScript(In.State);
			Out.DurationSeconds = In.DurationSeconds;
			Out.FramesWritten = In.Counters.FramesWritten;
			Out.FramesDropped = In.Counters.FramesDropped;
			Out.FenceTimeouts = In.Counters.FenceTimeouts;
			Out.FailedEncoderOpens = In.Counters.FailedEncoderOpens;
			Out.EncodeSize = In.EncodeSize;
			Out.VideoBackend = In.VideoBackend;
			Out.AudioBackend = In.AudioBackend;
			Out.StopReason = ToScript(In.StopReason);
			Out.Warnings = In.Warnings;
			return Out;
		}

		TAutoConsoleVariable<int32> CVarMinFreeDiskMB(
			TEXT("RealtimeRecorder.MinFreeDiskMB"),
			1024,
			TEXT("Recordings started through URealtimeRecorderSubsystem stop with DiskSpace when the output volume has less free space than this; 0 disables the check."));

		FRecordingSettings MakeSettings(const FRealtimeRecordingRequest& Request)
		{
			FRecordingSettings Settings;
			Settings.MinFreeDiskBytes = static_cast<uint64>(FMath::Max(0, CVarMinFreeDiskMB.GetValueOnGameThread())) * 1024 * 1024;
			Settings.FrameRate = Request.FrameRate;
			Settings.VideoBitrateKbps = Request.VideoBitrateKbps;
			Settings.VideoCodec = Request.Codec == ERealtimeRecordingCodec::VP9 ? EVideoCodec::VP9 : EVideoCodec::H264;
			Settings.WarmupFrames = Request.WarmupFrames;
			Settings.MaxDurationSeconds = Request.MaxDurationSeconds;
			Settings.AudioCodec = Request.AudioCodec == ERealtimeRecordingAudioCodec::AAC ? EAudioCodec::AAC
				: Request.AudioCodec == ERealtimeRecordingAudioCodec::Opus ? EAudioCodec::Opus : EAudioCodec::Auto;
			return Settings;
		}

		/** The request's numeric settings, which every start path checks; the source and path are checked by their own path. */
		bool ValidateRequestSettings(const FRealtimeRecordingRequest& Request, FString& OutError)
		{
			if (Request.FrameRate < 1 || Request.FrameRate > 120)
			{
				OutError = FString::Printf(TEXT("[BadRequest] FrameRate must be 1 to 120, not %d."), Request.FrameRate);
				return false;
			}
			if (Request.VideoBitrateKbps < 500 || Request.VideoBitrateKbps > 200000)
			{
				OutError = FString::Printf(TEXT("[BadRequest] VideoBitrateKbps must be 500 to 200000, not %d."), Request.VideoBitrateKbps);
				return false;
			}
			if (Request.MaxResolution != 0 && (Request.MaxResolution < 16 || Request.MaxResolution > 16384))
			{
				OutError = FString::Printf(TEXT("[BadRequest] MaxResolution must be 0 (the source size) or 16 to 16384, not %d."), Request.MaxResolution);
				return false;
			}
			if (Request.WarmupFrames < 0 || Request.WarmupFrames > 600)
			{
				OutError = FString::Printf(TEXT("[BadRequest] WarmupFrames must be 0 to 600, not %d."), Request.WarmupFrames);
				return false;
			}
			if (Request.MaxDurationSeconds < 0.0 || !FMath::IsFinite(Request.MaxDurationSeconds))
			{
				OutError = TEXT("[BadRequest] MaxDurationSeconds must be 0 (until stopped) or positive.");
				return false;
			}
			return true;
		}

		bool IsRecordableWorld(const UWorld* World)
		{
			return IsValid(World) && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE)
				&& GEngine != nullptr && GEngine->GetWorldContextFromWorld(World) != nullptr;
		}
	}

}

// Named one by one: a namespace-wide using would make UE::RealtimeRecorder::EVideoCodec collide with AVCodecs' EVideoCodec.
using UE::RealtimeRecorder::ECapturePoint;
using UE::RealtimeRecorder::EStopReason;
using UE::RealtimeRecorder::EVideoEncoderOpenFailure;
using UE::RealtimeRecorder::FRealtimeRecording;
using UE::RealtimeRecorder::FRecordingProgress;
using UE::RealtimeRecorder::FRecordingResult;
using UE::RealtimeRecorder::FRecordingSettings;
using UE::RealtimeRecorder::IAudioProducer;
using UE::RealtimeRecorder::ISink;
using UE::RealtimeRecorder::IVideoProducer;
using UE::RealtimeRecorder::MakeGameViewportProducer;
using UE::RealtimeRecorder::MakeMp4Sink;
using UE::RealtimeRecorder::MakeRenderTargetProducer;
using UE::RealtimeRecorder::MakeSubmixAudioProducer;
using UE::RealtimeRecorder::Private::IsRecordableWorld;
using UE::RealtimeRecorder::Private::MakeSettings;
using UE::RealtimeRecorder::Private::RaiseRecorderError;
using UE::RealtimeRecorder::Private::ToScript;

void URealtimeRecorderSubsystem::Deinitialize()
{
	bShuttingDown = true;
	// Every stop starts before any is waited for, so recordings finalize side by side and the bounded waits overlap.
	for (TPair<FGuid, FRecordingEntry>& Pair : Recordings)
	{
		if (!Pair.Value.bFinished && Pair.Value.Recording.IsValid())
		{
			Pair.Value.Recording->Stop(EStopReason::Shutdown);
		}
	}
	for (TPair<FGuid, FRecordingEntry>& Pair : Recordings)
	{
		if (!Pair.Value.bFinished && Pair.Value.Recording.IsValid())
		{
			const FRecordingResult Result = Pair.Value.Recording->StopAndWait(EStopReason::Shutdown);
			if (Result.State == UE::RealtimeRecorder::ERecordingState::Finalizing)
			{
				// Outstanding requests receive the shutdown error below.
				continue;
			}
			Pair.Value.bFinished = true;
			Pair.Value.Result = ToScript(Result, Pair.Key);
			Pair.Value.Error = Result.Error;
		}
	}
	// Results waiting on a recording finalized above complete with it; the rest learn the subsystem is going away.
	TArray<FGuid> Ids;
	Recordings.GetKeys(Ids);
	for (const FGuid& Id : Ids)
	{
		CompletePending(Id);
	}
	for (UAsyncResultRealtimeRecording* Pending : PendingResults)
	{
		if (Pending != nullptr && !Pending->bIsComplete)
		{
			Pending->SetError(TEXT("[Unavailable] The Realtime Recorder subsystem is shutting down."));
		}
	}
	PendingResults.Reset();
	PendingResultsById.Reset();
	Recordings.Reset();
	Super::Deinitialize();
}

FString URealtimeRecorderSubsystem::GetFileDirectory() const
{
	return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealtimeRecordings"));
}

bool URealtimeRecorderSubsystem::ValidateRequest(const FRealtimeRecordingRequest& Request, FString& OutAbsolutePath, FString& OutError) const
{
	if (!UE::RealtimeRecorder::Private::ValidateRequestSettings(Request, OutError))
	{
		return false;
	}
	if (Request.FilePath.IsEmpty())
	{
		OutError = TEXT("[BadRequest] FilePath is required.");
		return false;
	}
	const FString Directory = GetFileDirectory();
	if (!FPaths::IsRelative(Request.FilePath))
	{
		OutError = FString::Printf(TEXT("[BadRequest] FilePath must be relative to %s."), *Directory);
		return false;
	}
	FString Absolute = FPaths::ConvertRelativePathToFull(Directory, Request.FilePath);
	FPaths::NormalizeFilename(Absolute);
	FPaths::CollapseRelativeDirectories(Absolute);
	// "x/../" collapses to the directory with a trailing slash, which IsUnderDirectory accepts; discarding such a
	// recording would delete the whole folder.
	while (Absolute.EndsWith(TEXT("/")))
	{
		Absolute.LeftChopInline(1);
	}
	if (!FPaths::IsUnderDirectory(Absolute, Directory) || FPaths::IsSamePath(Absolute, Directory))
	{
		OutError = FString::Printf(TEXT("[BadRequest] FilePath must stay inside %s."), *Directory);
		return false;
	}
	IFileManager& FileManager = IFileManager::Get();
	if (UE::RealtimeRecorder::Private::FOutputReservation::ContainsLink(Absolute)
		|| FileManager.IsSymlink(*(Absolute + TEXT(".partial"))))
	{
		OutError = FString::Printf(TEXT("[BadRequest] FilePath must not traverse or target a symbolic link or junction under %s."), *Directory);
		return false;
	}
	if (!FPaths::GetExtension(Absolute).Equals(TEXT("mp4"), ESearchCase::IgnoreCase))
	{
		OutError = TEXT("[BadRequest] FilePath must end in .mp4 for recording.");
		return false;
	}
	const FString PartialPath = Absolute + TEXT(".partial");
	if (FileManager.FileExists(*PartialPath))
	{
		OutError = FString::Printf(TEXT("[BadRequest] A partial recording already exists at %s; recover or remove it before recording to %s."), *PartialPath, *Absolute);
		return false;
	}
	if (IsOutputPathOwnedByAnother(FGuid(), Absolute, MAX_uint64))
	{
		OutError = FString::Printf(TEXT("[BadRequest] A running recording already writes %s."), *Absolute);
		return false;
	}
	OutAbsolutePath = Absolute;
	return true;
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartRecording(const FRealtimeRecordingRequest& Request)
{
	FString Error;
	const FRealtimeRecordingHandle Handle = StartFromRequest(Request, Error);
	if (!Handle.Id.IsValid())
	{
		RaiseRecorderError(Error);
	}
	return Handle;
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartFromRequest(const FRealtimeRecordingRequest& Request, FString& OutError)
{
	FString FilePath;
	if (bShuttingDown)
	{
		OutError = TEXT("[Unavailable] The Realtime Recorder subsystem is shutting down.");
		return FRealtimeRecordingHandle();
	}
	if (!ValidateRequest(Request, FilePath, OutError))
	{
		return FRealtimeRecordingHandle();
	}

	TSharedPtr<IVideoProducer, ESPMode::ThreadSafe> Producer;
	TSharedPtr<IAudioProducer, ESPMode::ThreadSafe> AudioProducer;
	switch (Request.Source)
	{
	case ERealtimeRecordingSource::GameViewport:
	{
		if (!IsRecordableWorld(Request.World))
		{
			OutError = TEXT("[NotFound] World must be a live Game or PIE world from ListWorlds.");
			return FRealtimeRecordingHandle();
		}
		UGameViewportClient* const ViewportClient = Request.World->GetGameViewport();
		if (ViewportClient == nullptr || ViewportClient->Viewport == nullptr)
		{
			OutError = TEXT("[NotFound] World has no game viewport.");
			return FRealtimeRecordingHandle();
		}
		Producer = MakeGameViewportProducer(*ViewportClient,
			Request.CapturePoint == ERealtimeRecordingCapturePoint::Rendered ? ECapturePoint::Rendered : ECapturePoint::Presented);
		break;
	}
	case ERealtimeRecordingSource::EditorViewport:
	{
		if (!EditorViewportResolver)
		{
			OutError = TEXT("[Unavailable] Editor viewports can only be recorded in the editor.");
			return FRealtimeRecordingHandle();
		}
		FString ResolveError;
		Producer = EditorViewportResolver(Request.ViewportId, ResolveError);
		if (!Producer.IsValid())
		{
			OutError = FString::Printf(TEXT("[NotFound] %s"), *ResolveError);
			return FRealtimeRecordingHandle();
		}
		break;
	}
	case ERealtimeRecordingSource::RenderTarget:
		if (!IsValid(Request.SourceTexture))
		{
			OutError = TEXT("[NotFound] SourceTexture must be a valid render target.");
			return FRealtimeRecordingHandle();
		}
		Producer = MakeRenderTargetProducer(*Request.SourceTexture);
		break;
	}

	if (Request.bCaptureAudio && Request.Source != ERealtimeRecordingSource::RenderTarget)
	{
		UWorld* AudioWorld = Request.Source == ERealtimeRecordingSource::GameViewport ? Request.World.Get() : nullptr;
		AudioProducer = MakeSubmixAudioProducer(AudioWorld, Request.AudioSubmix);
	}
	return StartWithProducer(Producer.ToSharedRef(), AudioProducer, { MakeMp4Sink(FilePath) }, Request, OutError);
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartRecording(UGameViewportClient& ViewportClient, const FRealtimeRecordingRequest& Request, FString& OutError)
{
	FString FilePath;
	if (!ValidateRequest(Request, FilePath, OutError))
	{
		return FRealtimeRecordingHandle();
	}
	if (ViewportClient.Viewport == nullptr)
	{
		OutError = TEXT("[NotFound] The game viewport client has no viewport.");
		return FRealtimeRecordingHandle();
	}
	const ECapturePoint CapturePoint = Request.CapturePoint == ERealtimeRecordingCapturePoint::Rendered ? ECapturePoint::Rendered : ECapturePoint::Presented;
	TSharedPtr<IAudioProducer, ESPMode::ThreadSafe> AudioProducer;
	if (Request.bCaptureAudio)
	{
		AudioProducer = MakeSubmixAudioProducer(ViewportClient.GetWorld(), Request.AudioSubmix);
	}
	return StartWithProducer(MakeGameViewportProducer(ViewportClient, CapturePoint), AudioProducer, { MakeMp4Sink(FilePath) }, Request, OutError);
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartRecording(const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
	const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe>& AudioProducer, TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
	const FRealtimeRecordingRequest& Request, FString& OutError)
{
	if (!UE::RealtimeRecorder::Private::ValidateRequestSettings(Request, OutError))
	{
		return FRealtimeRecordingHandle();
	}
	const FRealtimeRecordingHandle Handle = StartWithProducer(Producer, AudioProducer, MoveTemp(Sinks), Request, OutError);
	MarkOwnedByCaller(Handle);
	return Handle;
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartRecording(const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
	const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe>& AudioProducer, TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
	const FRecordingSettings& Settings, FString& OutError, EVideoEncoderOpenFailure* OutEncoderFailure)
{
	const FRealtimeRecordingHandle Handle = StartWithSettings(Producer, AudioProducer, MoveTemp(Sinks), Settings, OutError, OutEncoderFailure);
	MarkOwnedByCaller(Handle);
	return Handle;
}

void URealtimeRecorderSubsystem::MarkOwnedByCaller(FRealtimeRecordingHandle Handle)
{
	if (FRecordingEntry* const Entry = Recordings.Find(Handle.Id))
	{
		Entry->bOwnedByCaller = true;
	}
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartWithProducer(const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
	const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe>& AudioProducer, TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
	const FRealtimeRecordingRequest& Request, FString& OutError)
{
	FRecordingSettings Settings = MakeSettings(Request);
	if (Request.MaxResolution > 0)
	{
		const FIntPoint SourceSize = Producer->GetSourceSize();
		Settings.EncodeSize = UE::RealtimeRecorder::FitEncodeSize(SourceSize, Request.MaxResolution);
		if (Settings.EncodeSize == FIntPoint::ZeroValue)
		{
			OutError = FString::Printf(TEXT("[NotFound] %dx%d source has no encodable size at MaxResolution %d"), SourceSize.X, SourceSize.Y, Request.MaxResolution);
			return FRealtimeRecordingHandle();
		}
	}
	return StartWithSettings(Producer, AudioProducer, MoveTemp(Sinks), Settings, OutError);
}

FRealtimeRecordingHandle URealtimeRecorderSubsystem::StartWithSettings(const TSharedRef<IVideoProducer, ESPMode::ThreadSafe>& Producer,
	const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe>& AudioProducer, TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks,
	const FRecordingSettings& Settings, FString& OutError, EVideoEncoderOpenFailure* OutEncoderFailure)
{
	if (OutEncoderFailure != nullptr)
	{
		*OutEncoderFailure = EVideoEncoderOpenFailure::None;
	}
	if (bShuttingDown)
	{
		OutError = TEXT("[Unavailable] The Realtime Recorder subsystem is shutting down.");
		return FRealtimeRecordingHandle();
	}
	TArray<FString> IncomingPaths;
	for (const TSharedRef<ISink, ESPMode::ThreadSafe>& Sink : Sinks)
	{
		const FString SinkPath = Sink->GetOutputPath();
		if (!SinkPath.IsEmpty() && !IncomingPaths.ContainsByPredicate([&SinkPath](const FString& Existing) { return UE::RealtimeRecorder::Private::IsSameOutputPath(Existing, SinkPath); }))
		{
			IncomingPaths.Add(SinkPath);
		}
	}
	for (const FString& SinkPath : IncomingPaths)
	{
		if (IsOutputPathOwnedByAnother(FGuid(), SinkPath, MAX_uint64))
		{
			OutError = FString::Printf(TEXT("[BadRequest] A running recording already writes %s."), *SinkPath);
			return FRealtimeRecordingHandle();
		}
	}
	TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Recording = FRealtimeRecording::Create(Producer, AudioProducer, MoveTemp(Sinks), Settings, OutError, OutEncoderFailure);
	if (!Recording.IsValid())
	{
		return FRealtimeRecordingHandle();
	}
	FRealtimeRecordingHandle Handle;
	Handle.Id = FGuid::NewGuid();
	FRecordingEntry& Entry = Recordings.Add(Handle.Id);
	Entry.Recording = Recording;
	Entry.FilePath = IncomingPaths.IsEmpty() ? FString() : IncomingPaths[0];
	Entry.OutputPaths = MoveTemp(IncomingPaths);
	Entry.StartOrder = NextStartOrder++;

	// One callback completes all waiters, including automatic stops and stops by the C++ caller.
	Recording->AddOnFinalized([WeakThis = TWeakObjectPtr<URealtimeRecorderSubsystem>(this), Id = Handle.Id](const FRecordingResult& Result)
	{
		if (URealtimeRecorderSubsystem* const This = WeakThis.Get())
		{
			This->OnRecordingFinished(Id, Result);
		}
	});
	return Handle;
}

bool URealtimeRecorderSubsystem::IsOutputPathOwnedByAnother(FGuid Id, const FString& FilePath, uint64 StartOrder) const
{
	if (FilePath.IsEmpty())
	{
		return false;
	}
	for (const TPair<FGuid, FRecordingEntry>& Pair : Recordings)
	{
		if (Pair.Key == Id)
		{
			continue;
		}
		if (Pair.Value.bFinished && Pair.Value.StartOrder <= StartOrder)
		{
			continue;
		}
		const bool bMatches = Pair.Value.OutputPaths.ContainsByPredicate([&FilePath](const FString& Path) { return UE::RealtimeRecorder::Private::IsSameOutputPath(Path, FilePath); });
		if (bMatches)
		{
			return true;
		}
	}
	return false;
}

void URealtimeRecorderSubsystem::DiscardOutput(FGuid Id, FRecordingEntry& Entry)
{
	if (!IsOutputPathOwnedByAnother(Id, Entry.FilePath, Entry.StartOrder))
	{
		for (const FString& Path : Entry.CreatedFiles)
		{
			if (!IFileManager::Get().Delete(*Path, false, true, true))
			{
				Entry.Error = FString::Printf(TEXT("could not discard '%s'"), *Path);
				Entry.Result.State = ERealtimeRecordingState::Failed;
				return;
			}
		}
	}
	Entry.CreatedFiles.Reset();
	Entry.Result.State = ERealtimeRecordingState::Discarded;
}

void URealtimeRecorderSubsystem::OnRecordingFinished(FGuid Id, const FRecordingResult& Result)
{
	if (FRecordingEntry* const Entry = Recordings.Find(Id))
	{
		Entry->bFinished = true;
		Entry->FramesAccepted = Result.Counters.FramesAccepted;
		Entry->Result = ToScript(Result, Id);
		Entry->Error = Result.Error;
		Entry->CreatedFiles = Result.CreatedFiles;
		// A discard that arrived while a stop was already finalizing may still have left finalized or partial output.
		if (Entry->bDiscardRequested && Result.State != UE::RealtimeRecorder::ERecordingState::Discarded)
		{
			DiscardOutput(Id, *Entry);
		}
		// The result is all the subsystem needs from here; the recording's capturers, sinks and frame records go once
		// every other holder lets go. Released on a later tick, since this can run inside the recording's own stop.
		if (Entry->Recording.IsValid())
		{
			AsyncTask(ENamedThreads::GameThread, [Released = MoveTemp(Entry->Recording)]() {});
			Entry->Recording.Reset();
		}
	}
	CompletePending(Id);
}

void URealtimeRecorderSubsystem::CompletePending(FGuid Id)
{
	const FRecordingEntry* const Entry = Recordings.Find(Id);
	if (Entry == nullptr || !Entry->bFinished)
	{
		return;
	}
	const bool bFailed = Entry->Result.State == ERealtimeRecordingState::Failed;
	const FRealtimeRecordingResult ResultSnapshot = Entry->Result;
	const FString ErrorSnapshot = bFailed
		? FString::Printf(TEXT("[Unavailable] The recording of %s failed: %s"), *Entry->FilePath, *Entry->Error)
		: FString();
	TArray<TObjectPtr<UAsyncResultRealtimeRecording>> Waiting;
	PendingResultsById.MultiFind(Id, Waiting);
	PendingResultsById.Remove(Id);
	for (UAsyncResultRealtimeRecording* const Pending : Waiting)
	{
		PendingResults.Remove(Pending);
		if (Pending == nullptr || Pending->bIsComplete)
		{
			continue;
		}
		if (bFailed)
		{
			Pending->SetError(ErrorSnapshot);
		}
		else
		{
			Pending->SetValue(ResultSnapshot);
		}
	}
}

UAsyncResultRealtimeRecording* URealtimeRecorderSubsystem::MakeFailedResult(const FString& Error) const
{
	UAsyncResultRealtimeRecording* const Result = NewObject<UAsyncResultRealtimeRecording>(GetTransientPackage());
	Result->SetError(Error);
	return Result;
}

UAsyncResultRealtimeRecording* URealtimeRecorderSubsystem::StopRecording(FRealtimeRecordingHandle Handle)
{
	FRecordingEntry* const Entry = Recordings.Find(Handle.Id);
	if (Entry == nullptr)
	{
		return MakeFailedResult(TEXT("[NotFound] No recording has this handle."));
	}
	if (Entry->bOwnedByCaller && !Entry->bFinished)
	{
		return MakeFailedResult(UE::RealtimeRecorder::Private::OwnedByCallerError);
	}
	UAsyncResultRealtimeRecording* const Result = NewObject<UAsyncResultRealtimeRecording>(GetTransientPackage());
	PendingResults.Add(Result);
	PendingResultsById.Add(Handle.Id, Result);
	if (Entry->bFinished)
	{
		CompletePending(Handle.Id);
		return Result;
	}
	Entry->Recording->Stop(EStopReason::Requested);
	return Result;
}

UAsyncResultRealtimeRecording* URealtimeRecorderSubsystem::Record(const FRealtimeRecordingRequest& Request)
{
	if (Request.MaxDurationSeconds <= 0.0)
	{
		return MakeFailedResult(TEXT("[BadRequest] Record requires a positive MaxDurationSeconds."));
	}
	// Failures to start complete the result with the error, so a caller that only awaits learns why.
	FString Error;
	const FRealtimeRecordingHandle Handle = StartFromRequest(Request, Error);
	if (!Handle.Id.IsValid())
	{
		return MakeFailedResult(Error);
	}
	UAsyncResultRealtimeRecording* const Result = NewObject<UAsyncResultRealtimeRecording>(GetTransientPackage());
	PendingResults.Add(Result);
	PendingResultsById.Add(Handle.Id, Result);
	return Result;
}

void URealtimeRecorderSubsystem::DiscardRecording(FRealtimeRecordingHandle Handle)
{
	FRecordingEntry* const Entry = Recordings.Find(Handle.Id);
	if (Entry == nullptr)
	{
		RaiseRecorderError(TEXT("[NotFound] No recording has this handle."));
		return;
	}
	if (Entry->bOwnedByCaller)
	{
		RaiseRecorderError(UE::RealtimeRecorder::Private::OwnedByCallerError);
		return;
	}
	const FGuid Id = Handle.Id;
	Entry->bDiscardRequested = true;
	if (Entry->bFinished)
	{
		// Already finished: delete what it wrote, unless a newer recording reused the path.
		if (Entry->Result.State != ERealtimeRecordingState::Discarded)
		{
			DiscardOutput(Id, *Entry);
		}
		return;
	}
	Entry->Recording->Discard();
}

FRealtimeRecordingProgress URealtimeRecorderSubsystem::GetProgress(FRealtimeRecordingHandle Handle) const
{
	FRealtimeRecordingProgress Progress;
	const FRecordingEntry* const Entry = Recordings.Find(Handle.Id);
	if (Entry == nullptr)
	{
		RaiseRecorderError(TEXT("[NotFound] No recording has this handle."));
		return Progress;
	}
	Progress.Handle = Handle;
	Progress.FilePath = Entry->FilePath;
	if (Entry->bFinished)
	{
		Progress.State = Entry->Result.State;
		Progress.DurationSeconds = Entry->Result.DurationSeconds;
		Progress.FramesAccepted = Entry->FramesAccepted;
		Progress.FramesWritten = Entry->Result.FramesWritten;
		Progress.FramesDropped = Entry->Result.FramesDropped;
		Progress.FenceTimeouts = Entry->Result.FenceTimeouts;
		Progress.FailedEncoderOpens = Entry->Result.FailedEncoderOpens;
		Progress.EncodeSize = Entry->Result.EncodeSize;
		Progress.VideoBackend = Entry->Result.VideoBackend;
		Progress.AudioBackend = Entry->Result.AudioBackend;
		Progress.Warnings = Entry->Result.Warnings;
		return Progress;
	}
	const FRecordingProgress Live = Entry->Recording->GetProgress();
	Progress.State = ToScript(Live.State);
	Progress.DurationSeconds = Live.DurationSeconds;
	Progress.FramesAccepted = Live.Counters.FramesAccepted;
	Progress.FramesWritten = Live.Counters.FramesWritten;
	Progress.FramesDropped = Live.Counters.FramesDropped;
	Progress.FenceTimeouts = Live.Counters.FenceTimeouts;
	Progress.FailedEncoderOpens = Live.Counters.FailedEncoderOpens;
	Progress.EncodeSize = Live.EncodeSize;
	Progress.VideoBackend = Live.VideoBackend;
	Progress.AudioBackend = Live.AudioBackend;
	Progress.Warnings = Live.Warnings;
	return Progress;
}

TArray<FRealtimeRecordingHandle> URealtimeRecorderSubsystem::ListRecordings() const
{
	TArray<FRealtimeRecordingHandle> Handles;
	for (const TPair<FGuid, FRecordingEntry>& Pair : Recordings)
	{
		FRealtimeRecordingHandle& Handle = Handles.AddDefaulted_GetRef();
		Handle.Id = Pair.Key;
	}
	return Handles;
}

TArray<FRealtimeRecorderWorldInfo> URealtimeRecorderSubsystem::ListWorlds() const
{
	TArray<FRealtimeRecorderWorldInfo> Worlds;
	if (GEngine == nullptr)
	{
		return Worlds;
	}
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		UWorld* const World = Context.World();
		const bool bListedType = Context.WorldType == EWorldType::Editor || Context.WorldType == EWorldType::PIE || Context.WorldType == EWorldType::Game;
		if (!IsValid(World) || !bListedType)
		{
			continue;
		}
		FRealtimeRecorderWorldInfo& Info = Worlds.AddDefaulted_GetRef();
		Info.World = World;
		Info.WorldType = Context.WorldType;
		Info.MapPath = World->GetOutermost()->GetName();
		Info.PIEInstance = Context.WorldType == EWorldType::PIE ? Context.PIEInstance : INDEX_NONE;
		Info.bHasViewport = IsRecordableWorld(World) && Context.GameViewport != nullptr && Context.GameViewport->Viewport != nullptr;
	}
	return Worlds;
}

TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> URealtimeRecorderSubsystem::FindRecording(FRealtimeRecordingHandle Handle) const
{
	const FRecordingEntry* const Entry = Recordings.Find(Handle.Id);
	return Entry ? Entry->Recording : nullptr;
}

void URealtimeRecorderSubsystem::SetEditorViewportResolver(FEditorViewportResolver Resolver)
{
	EditorViewportResolver = MoveTemp(Resolver);
}
