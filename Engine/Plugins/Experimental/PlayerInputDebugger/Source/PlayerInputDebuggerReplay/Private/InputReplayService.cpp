// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InputReplayService.h"

#include "Containers/StringConv.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "CoreGlobals.h"
#include "HAL/InputThread.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "InputReplayLog.h"
#include "InputReplayPlayer.h"
#include "InputReplayRecorder.h"
#include "InputReplayRecordingMessageHandler.h"
#include "InputReplaySerialization.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::InputReplay::Private
{
	static TUniquePtr<FInputReplayService> GServiceSingleton;

	// Latched by TearDown so a late console command cannot resurrect the
	// service on a dying engine (the OnPreExit teardown runs well before
	// module unload).
	static bool GServiceTornDown = false;

	static TAutoConsoleVariable<float> CVarTimeScale(
		TEXT("Input.Replay.TimeScale"),
		1.0f,
		TEXT("Playback speed multiplier for Input.Replay.Play. 1 = recorded speed."),
		ECVF_Default);

	static TAutoConsoleVariable<bool> CVarLoop(
		TEXT("Input.Replay.Loop"),
		false,
		TEXT("When true, Input.Replay.Play repeats the recording until Input.Replay.Stop."),
		ECVF_Default);

	static TAutoConsoleVariable<bool> CVarRemapToPrimaryUser(
		TEXT("Input.Replay.RemapToPrimaryUser"),
		true,
		TEXT("When true, recorded platform-user/device ids are remapped to this machine's primary user and default device during playback,\n")
		TEXT("so gamepad input recorded on any pairing drives local player 0. Set to false to replay the recorded ids verbatim."),
		ECVF_Default);

	static TAutoConsoleVariable<bool> CVarConsumeRealInput(
		TEXT("Input.Replay.ConsumeRealInputDuringPlayback"),
		false,
		TEXT("When true, real hardware input is swallowed while a recording plays back, so the operator cannot contaminate the repro.\n")
		TEXT("Only supported while the dedicated input thread is off (input.UseInputThread 0); ignored with a warning otherwise."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarInjectAtDevicePoll(
		TEXT("Input.Replay.InjectAtDevicePoll"),
		0,
		TEXT("Set this value to 0, 1, or 2. Mode 0 dispatches all events on the game thread. Mode 1 polls gamepad events.\n")
		TEXT("Mode 2 also polls supported keyboard and mouse events on the Platform channel. Each polled event enters the pipeline on the next device poll.\n")
		TEXT("The poll log records script time, poll cycles, polling thread, channel, and handler return cycles. Mode 2 sends the full keyboard and mouse sequence on the game thread if one event needs a cursor change."),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarStartDelay(
		TEXT("Input.Replay.StartDelay"),
		0.0f,
		TEXT("Seconds to wait after Input.Replay.Record.Start / Input.Replay.Play before actually starting, giving time to set the game up.\n")
		TEXT("A countdown progress bar shows in the game viewport while waiting. 0 = start immediately."),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarRecordDuration(
		TEXT("Input.Replay.Record.Duration"),
		0.0f,
		TEXT("When greater than zero, recordings automatically stop after this many seconds. 0 = record until Input.Replay.Record.Stop."),
		ECVF_Default);

	static TAutoConsoleVariable<FString> CVarRecordingDirectory(
		TEXT("Input.Replay.Directory"),
		TEXT(""),
		TEXT("Override directory for input recordings and uploads; must be writable on this platform.\n")
		TEXT("Empty uses ProjectPersistentDownloadDir/InputRecordings. On a console where the default mount is not writable\n")
		TEXT("(e.g. no download-data storage configured), point this at a writable path, e.g. Input.Replay.Directory /data/InputRecordings."),
		ECVF_Default);

	/**
	 * Strips Delay=/Duration= tokens (per-invocation overrides of the
	 * Input.Replay.StartDelay / Input.Replay.Record.Duration CVar defaults)
	 * from a command's arguments; whatever token remains is the file name.
	 */
	static FString ParseStartArgs(const TArray<FString>& Args, FInputReplayStartOptions& InOutOptions)
	{
		FString FileName;
		for (const FString& Arg : Args)
		{
			if (FParse::Value(*Arg, TEXT("Delay="), InOutOptions.DelaySeconds))
			{
				continue;
			}
			if (FParse::Value(*Arg, TEXT("Duration="), InOutOptions.DurationSeconds))
			{
				continue;
			}
			if (FParse::Value(*Arg, TEXT("WaitForPawn="), InOutOptions.WaitForPawnClass))
			{
				continue;
			}
			FileName = Arg;
		}
		return FileName;
	}

	static FInputReplayPlayer::FPlaybackOptions MakePlaybackOptionsFromCVars()
	{
		FInputReplayPlayer::FPlaybackOptions Options;
		Options.TimeScale = CVarTimeScale.GetValueOnGameThread();
		Options.bLoop = CVarLoop.GetValueOnGameThread();
		Options.bRemapToPrimaryUser = CVarRemapToPrimaryUser.GetValueOnGameThread();
		Options.DevicePollMode = FMath::Clamp(CVarInjectAtDevicePoll.GetValueOnGameThread(), 0, 2);
		return Options;
	}

	static FAutoConsoleCommand CmdRecordStart(
		TEXT("Input.Replay.Record.Start"),
		TEXT("Start recording all platform input events.\n")
		TEXT("Usage: Input.Replay.Record.Start [file] [Delay=seconds] [Duration=seconds] [WaitForPawn=ClassNameText]\n")
		TEXT("Bare file names go to the input recordings directory (Input.Replay.Directory, else ProjectPersistentDownloadDir/InputRecordings); empty generates a timestamped name.\n")
		TEXT("Delay/Duration default to the Input.Replay.StartDelay / Input.Replay.Record.Duration CVars.\n")
		TEXT("WaitForPawn holds the delay until the first local player controls a pawn whose class name contains that text (case-insensitive)."),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			if (!FInputReplayService::IsAvailable())
			{
				UE_LOGF(LogInputReplay, Warning, "Input replay is unavailable in this process.");
				return;
			}
			FInputReplayStartOptions Options;
			Options.DelaySeconds = CVarStartDelay.GetValueOnGameThread();
			Options.DurationSeconds = CVarRecordDuration.GetValueOnGameThread();
			const FString FileName = ParseStartArgs(Args, Options);

			FString Message;
			const bool bOk = FInputReplayService::Get().StartRecording(FileName, Message, Options);
			UE_LOGF(LogInputReplay, Log, "Record.Start: %ls%ls", bOk ? TEXT("") : TEXT("FAILED - "), *Message);
		}));

	static FAutoConsoleCommand CmdRecordStop(
		TEXT("Input.Replay.Record.Stop"),
		TEXT("Stop the active input recording and finalize the file."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (!FInputReplayService::IsAvailable())
			{
				return;
			}
			FString Message;
			const bool bOk = FInputReplayService::Get().StopRecording(Message);
			UE_LOGF(LogInputReplay, Log, "Record.Stop: %ls", *Message);
		}));

	static FAutoConsoleCommand CmdPlay(
		TEXT("Input.Replay.Play"),
		TEXT("Play back a recorded input file.\n")
		TEXT("Usage: Input.Replay.Play <file> [Delay=seconds] [WaitForPawn=ClassNameText]\n")
		TEXT("Bare names resolve against the input recordings directory (Input.Replay.Directory, else ProjectPersistentDownloadDir/InputRecordings); Delay defaults to the Input.Replay.StartDelay CVar.\n")
		TEXT("WaitForPawn holds the delay until the first local player controls a pawn whose class name contains that text (case-insensitive).\n")
		TEXT("Playback tuning: Input.Replay.TimeScale, Input.Replay.Loop, Input.Replay.RemapToPrimaryUser, Input.Replay.ConsumeRealInputDuringPlayback."),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			if (!FInputReplayService::IsAvailable())
			{
				UE_LOGF(LogInputReplay, Warning, "Input replay is unavailable in this process.");
				return;
			}
			FInputReplayStartOptions Options;
			Options.DelaySeconds = CVarStartDelay.GetValueOnGameThread();
			const FString FileName = ParseStartArgs(Args, Options);
			if (FileName.IsEmpty())
			{
				UE_LOGF(LogInputReplay, Warning, "Usage: Input.Replay.Play <file> [Delay=seconds]");
				return;
			}

			FString Message;
			const bool bOk = FInputReplayService::Get().StartPlayback(FileName, Message, Options);
			UE_LOGF(LogInputReplay, Log, "Play: %ls%ls", bOk ? TEXT("") : TEXT("FAILED - "), *Message);
		}));

	static FAutoConsoleCommand CmdStop(
		TEXT("Input.Replay.Stop"),
		TEXT("Stop the active input playback, releasing any held keys/buttons."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (!FInputReplayService::IsAvailable())
			{
				return;
			}
			FString Message;
			FInputReplayService::Get().StopPlayback(Message);
			UE_LOGF(LogInputReplay, Log, "Stop: %ls", *Message);
		}));

	static FAutoConsoleCommand CmdOpenFolder(
		TEXT("Input.Replay.OpenFolder"),
		TEXT("Open the input recordings folder (Input.Replay.Directory, else ProjectPersistentDownloadDir/InputRecordings) in the OS file browser. Desktop platforms only."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
#if PLATFORM_DESKTOP
			const FString Folder = FPaths::ConvertRelativePathToFull(FInputReplayService::GetDefaultRecordingDirectory());
			// Create it first so the command works before the first recording.
			IFileManager::Get().MakeDirectory(*Folder, /*Tree*/ true);
			FPlatformProcess::ExploreFolder(*Folder);
#else
			UE_LOGF(LogInputReplay, Warning, "Input.Replay.OpenFolder is only supported on desktop platforms.");
#endif
		}));

	static FAutoConsoleCommand CmdStatus(
		TEXT("Input.Replay.Status"),
		TEXT("Print the current input replay state."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (!FInputReplayService::IsAvailable())
			{
				UE_LOGF(LogInputReplay, Log, "Status: unavailable in this process.");
				return;
			}
			const FInputReplayStatus Status = FInputReplayService::Get().GetStatus();
			switch (Status.State)
			{
			case FInputReplayStatus::EState::Recording:
				UE_LOGF(LogInputReplay, Log, "Status: RECORDING '%ls' - %d events, %.1fs, %ls source.",
					*Status.File, Status.EventCount, Status.ElapsedSeconds, Status.bPipelineSource ? TEXT("input-thread pipeline") : TEXT("direct handler"));
				break;
			case FInputReplayStatus::EState::Playing:
				UE_LOGF(LogInputReplay, Log, "Status: PLAYING '%ls' - %d/%d events, %.1fs.",
					*Status.File, Status.EventsDispatched, Status.EventCount, Status.ElapsedSeconds);
				break;
			default:
				UE_LOGF(LogInputReplay, Log, "Status: idle.");
				break;
			}
		}));

	/** When an armed action will begin, for the command acks ("starts in 5.0s"). */
	static FString DescribePendingStart(const FInputReplayStartOptions& Options)
	{
		if (Options.WaitForPawnClass.IsEmpty())
		{
			return FString::Printf(TEXT("starts in %.1fs"), Options.DelaySeconds);
		}
		return FString::Printf(TEXT("starts %.1fs after the first local player controls a pawn whose class name contains '%s'"),
			Options.DelaySeconds, *Options.WaitForPawnClass);
	}
} // namespace UE::InputReplay::Private

FInputReplayService& FInputReplayService::Get()
{
	using namespace UE::InputReplay::Private;
	if (!GServiceSingleton.IsValid())
	{
		GServiceSingleton = TUniquePtr<FInputReplayService>(new FInputReplayService());
	}
	return *GServiceSingleton;
}

FInputReplayService* FInputReplayService::TryGet()
{
	return UE::InputReplay::Private::GServiceSingleton.Get();
}

bool FInputReplayService::IsAvailable()
{
	return !UE::InputReplay::Private::GServiceTornDown && FGenericPlatformInputPump::Get().GetApplication().IsValid();
}

void FInputReplayService::TearDown()
{
	UE::InputReplay::Private::GServiceTornDown = true;
	UE::InputReplay::Private::GServiceSingleton.Reset();
}

FInputReplayService::FInputReplayService()
	: Recorder(MakeUnique<FInputReplayRecorder>())
	, Player(MakeUnique<FInputReplayPlayer>())
{
	Recorder->OnEventCaptured.BindLambda([this](const FInputReplayEvent& Event)
	{
		const FString Json = UE::InputReplay::EventToJsonLine(Event);
		CollectFeedLine(FString(TEXT("[REC] ")) + Json);
		if (bStreamingRecording)
		{
			// The streamed file wants the raw line (no [REC] prefix).
			CollectStreamLine(Json);
		}
	});
	Player->OnEventDispatched.BindLambda([this](const FInputReplayEvent& Event)
	{
		CollectFeedLine(FString(TEXT("[PLAY] ")) + UE::InputReplay::EventToJsonLine(Event));
	});

	// OnBeginFrame runs at the top of the engine frame, ahead of this frame's
	// input pumping and queue drains: events injected here reach Slate this
	// frame in both input-thread modes.
	FCoreDelegates::OnBeginFrame.AddRaw(this, &FInputReplayService::Tick);
}

FInputReplayService::~FInputReplayService()
{
	FCoreDelegates::OnBeginFrame.RemoveAll(this);

	CancelPendingAction();
	RemoveCountdownOverlay();

	FString Discard;
	StopPlayback(Discard);
	EndRecordingStream();
	Recorder->Stop();
}

void FInputReplayService::Tick()
{
	TickPendingAction();

	const bool bWasPlaying = Player->IsPlaying();

	Player->Tick();
	Recorder->Tick();

	if (bWasPlaying && !Player->IsPlaying())
	{
		ClearConsumeRealInput();
	}

	if (Recorder->IsRecording() && ActiveRecordingDurationSeconds > 0.0f && Recorder->GetElapsedSeconds() >= ActiveRecordingDurationSeconds)
	{
		const float Duration = ActiveRecordingDurationSeconds;
		FString Message;
		StopRecording(Message);
		UE_LOGF(LogInputReplay, Log, "Recording auto-stopped after %.1fs: %ls", Duration, *Message);
	}

	UpdateCountdownOverlay();

	FlushStreamBatch();
	FlushFeedBatch();
}

void FInputReplayService::ArmPendingAction(EPendingReplayAction Action, const FString& Path, const FInputReplayStartOptions& Options)
{
	PendingAction = Action;
	PendingFile = Path;
	PendingOptions = Options;
	PendingStartPlatformSeconds = FPlatformTime::Seconds() + Options.DelaySeconds;
	UpdateCountdownOverlay();
}

void FInputReplayService::CancelPendingAction()
{
	PendingAction = EPendingReplayAction::None;
	PendingFile.Reset();
}

double FInputReplayService::GetPendingRemainingSeconds() const
{
	return FMath::Max(0.0, PendingStartPlatformSeconds - FPlatformTime::Seconds());
}

static const APawn* FindFirstLocalPlayerPawn()
{
	if (!GEngine)
	{
		return nullptr;
	}

	for (const FWorldContext& WorldContext : GEngine->GetWorldContexts())
	{
		const UWorld* World = WorldContext.World();
		if ((WorldContext.WorldType == EWorldType::Game || WorldContext.WorldType == EWorldType::PIE) && World)
		{
			const APlayerController* PlayerController = World->GetFirstPlayerController();
			if (PlayerController && PlayerController->IsLocalController())
			{
				return PlayerController->GetPawn();
			}
		}
	}
	return nullptr;
}

void FInputReplayService::TickPendingAction()
{
	if (PendingAction == EPendingReplayAction::None)
	{
		return;
	}

	if (!PendingOptions.WaitForPawnClass.IsEmpty())
	{
		const APawn* Pawn = FindFirstLocalPlayerPawn();
		if (!Pawn || !Pawn->GetClass()->GetName().Contains(PendingOptions.WaitForPawnClass))
		{
			PendingStartPlatformSeconds = FPlatformTime::Seconds() + PendingOptions.DelaySeconds;
			return;
		}

		UE_LOGF(LogInputReplay, Log, "Local player controls %ls; starting in %.1fs.", *Pawn->GetName(), PendingOptions.DelaySeconds);
		PendingOptions.WaitForPawnClass.Reset();
		PendingStartPlatformSeconds = FPlatformTime::Seconds() + PendingOptions.DelaySeconds;
	}

	if (FPlatformTime::Seconds() < PendingStartPlatformSeconds)
	{
		return;
	}

	const EPendingReplayAction Action = PendingAction;
	const FString Path = PendingFile;
	const FInputReplayStartOptions Options = PendingOptions;
	CancelPendingAction();

	FString Message;
	bool bOk = false;
	if (Action == EPendingReplayAction::Record)
	{
		bOk = BeginRecordingNow(Path, Options, Message);
	}
	else
	{
		// The file was already loaded and validated when the delayed start was
		// requested; only the dispatch clock starts here.
		bOk = Player->StartLoaded(Message);
		if (bOk && UE::InputReplay::Private::CVarConsumeRealInput.GetValueOnGameThread())
		{
			ApplyConsumeRealInput();
		}
	}

	UE_LOGF(LogInputReplay, Log, "Delayed %ls start: %ls%ls",
		Action == EPendingReplayAction::Record ? TEXT("recording") : TEXT("playback"),
		bOk ? TEXT("") : TEXT("FAILED - "), *Message);

	if (!bOk)
	{
		// A fire-time failure has no command ack to ride; put it on the live
		// feed so a connected tool shows it instead of silently going idle.
		PendingFeedLines.Add(FString::Printf(TEXT("[ERROR] Delayed %s start failed: %s"),
			Action == EPendingReplayAction::Record ? TEXT("recording") : TEXT("playback"), *Message));
	}
}

bool FInputReplayService::IsFeedCollectionActive() const
{
	// A consumer that stopped polling stops the per-event string cost within a
	// few seconds; the endpoint refreshes interest on every status request.
	constexpr double FeedInterestTimeoutSeconds = 5.0;
	return LastFeedInterestSeconds > 0.0
		&& (FPlatformTime::Seconds() - LastFeedInterestSeconds) < FeedInterestTimeoutSeconds;
}

void FInputReplayService::NotifyFeedConsumerActive()
{
	LastFeedInterestSeconds = FPlatformTime::Seconds();
}

void FInputReplayService::CollectFeedLine(const FString& Line)
{
	if (!IsFeedCollectionActive())
	{
		return;
	}

	// Cap per frame so a mouse-heavy recording cannot flood the message bus;
	// the drop count keeps the truncation visible to the consumer. (This is the
	// best-effort live feed; the streamed-recording path below is uncapped.)
	constexpr int32 MaxFeedLinesPerFrame = 64;
	if (PendingFeedLines.Num() >= MaxFeedLinesPerFrame)
	{
		++PendingFeedDropped;
		return;
	}

	PendingFeedLines.Add(Line);
}

void FInputReplayService::CollectStreamLine(const FString& Line)
{
	// Uncapped and ungated: a streamed recording must be lossless, so every
	// event line is queued for this frame's batch regardless of consumer polling.
	PendingStreamLines.Add(Line);
	++StreamTotalLines;
}

void FInputReplayService::FlushStreamBatch()
{
	if (!bStreamingRecording || PendingStreamLines.IsEmpty())
	{
		return;
	}

	RecordingStreamBatchDelegate.ExecuteIfBound(StreamRecordingId, StreamNextSerial, PendingStreamLines);
	++StreamNextSerial;
	bStreamAnyBatches = true;
	PendingStreamLines.Reset();
}

void FInputReplayService::EndRecordingStream()
{
	if (!bStreamingRecording)
	{
		return;
	}

	// Ship the final frame's events before signalling end.
	FlushStreamBatch();

	const uint64 FinalSerial = bStreamAnyBatches ? (StreamNextSerial - 1) : 0;
	RecordingStreamEndDelegate.ExecuteIfBound(StreamRecordingId, FinalSerial, StreamTotalLines, bStreamAnyBatches);

	bStreamingRecording = false;
	StreamRecordingId.Invalidate();
	StreamNextSerial = 0;
	StreamTotalLines = 0;
	bStreamAnyBatches = false;
	PendingStreamLines.Reset();
}

void FInputReplayService::FlushFeedBatch()
{
	if (PendingFeedLines.IsEmpty() && PendingFeedDropped == 0)
	{
		return;
	}

	EventFeedBatchDelegate.ExecuteIfBound(PendingFeedLines, PendingFeedDropped);
	PendingFeedLines.Reset();
	PendingFeedDropped = 0;
}

FString FInputReplayService::GetDefaultRecordingDirectory()
{
	// Explicit override wins - the writable location on a given console/title is
	// configuration-dependent, so it must be settable without a code change.
	const FString Override = UE::InputReplay::Private::CVarRecordingDirectory.GetValueOnGameThread();
	if (!Override.IsEmpty())
	{
		return Override;
	}

	// Otherwise ProjectPersistentDownloadDir: the engine's designated
	// writable-at-runtime location. On desktop/editor it resolves under Saved,
	// so recordings stay easy to find there.
	return FPaths::Combine(FPaths::ProjectPersistentDownloadDir(), TEXT("InputRecordings"));
}

FString FInputReplayService::GetUploadCacheDirectory()
{
	return FPaths::Combine(GetDefaultRecordingDirectory(), TEXT("Uploaded"));
}

FString FInputReplayService::MakeAutoRecordingFileName()
{
	FString Project = FApp::GetProjectName();
	if (Project.IsEmpty())
	{
		Project = TEXT("Unknown");
	}

	const FString Platform = FPlatformProperties::IniPlatformName();

	// Target type is derived from runtime mode + compile-time platform traits
	// (a Client/Server target sets IsClientOnly/IsServerOnly; Editor is a
	// runtime-mode check per the standards truth table).
	FString TargetType;
	if (GIsEditor && !IsRunningCommandlet())
	{
		TargetType = TEXT("Editor");
	}
	else if (IsRunningDedicatedServer() || FPlatformProperties::IsServerOnly())
	{
		TargetType = TEXT("Server");
	}
	else if (FPlatformProperties::IsClientOnly())
	{
		TargetType = TEXT("Client");
	}
	else
	{
		TargetType = TEXT("Game");
	}

	const FString Timestamp = FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"));

	// Spaces (possible in a project name) would make the file awkward to type.
	FString Name = FString::Printf(TEXT("InputReplay_%s_%s_%s_%s"), *Project, *Platform, *TargetType, *Timestamp);
	Name.ReplaceInline(TEXT(" "), TEXT("-"));
	return Name + TEXT(".jsonl");
}

bool FInputReplayService::SaveUploadedRecording(const FString& BaseName, const TArray<uint8>& Bytes, FString& OutPath, FString& OutError)
{
	// Strip any path components a tool might have sent; the cache dir is ours.
	FString CleanName = FPaths::GetCleanFilename(BaseName);
	if (CleanName.IsEmpty())
	{
		CleanName = TEXT("Uploaded.jsonl");
	}
	if (FPaths::GetExtension(CleanName).IsEmpty())
	{
		CleanName += TEXT(".jsonl");
	}

	OutPath = FPaths::Combine(GetUploadCacheDirectory(), CleanName);

	// Create the directory from the final path (same form the write uses) so the
	// two never resolve to different sandbox locations.
	const FString Directory = FPaths::GetPath(OutPath);
	if (!IFileManager::Get().MakeDirectory(*Directory, /*Tree*/ true) && !IFileManager::Get().DirectoryExists(*Directory))
	{
		OutError = FString::Printf(TEXT("Could not create upload cache directory '%s'."), *Directory);
		return false;
	}

	if (!FFileHelper::SaveArrayToFile(Bytes, *OutPath))
	{
		OutError = FString::Printf(TEXT("Could not write uploaded recording to '%s'."), *OutPath);
		return false;
	}

	UE_LOGF(LogInputReplay, Log, "Cached uploaded recording (%d bytes) to '%ls'.", Bytes.Num(), *OutPath);
	return true;
}

FString FInputReplayService::ResolveRecordingPath(const FString& FileName, bool bGenerateWhenEmpty) const
{
	FString Result = FileName;
	if (Result.IsEmpty() && bGenerateWhenEmpty)
	{
		Result = MakeAutoRecordingFileName();
	}

	// Only bare names route to the default directory; anything with a path
	// separator is a caller-chosen location (engine-relative paths like
	// FPaths::AutomationTransientDir() count as such and must not be prefixed).
	const bool bBareName = !Result.Contains(TEXT("/")) && !Result.Contains(TEXT("\\"));
	if (bBareName)
	{
		Result = FPaths::Combine(GetDefaultRecordingDirectory(), Result);
	}

	if (FPaths::GetExtension(Result).IsEmpty())
	{
		Result += TEXT(".jsonl");
	}

	return FPaths::ConvertRelativePathToFull(Result);
}

bool FInputReplayService::StartRecording(const FString& OptionalFileName, FString& OutMessage, const FInputReplayStartOptions& Options)
{
	if (PendingAction != EPendingReplayAction::None)
	{
		OutMessage = TEXT("A delayed start is already counting down; stop it first.");
		return false;
	}

	// Reject an already-active recording up front, on both the delayed and the
	// immediate path. The immediate path (BeginRecordingNow) tears down and
	// re-applies the exclusive-playback consume wrapper before the recorder
	// itself would reject the start, which strands consume state on the wrong
	// owner even though the command failed.
	if (Recorder->IsRecording())
	{
		OutMessage = TEXT("Already recording.");
		return false;
	}

	const FString Path = ResolveRecordingPath(OptionalFileName, /*bGenerateWhenEmpty*/ true);

	if (Options.DelaySeconds > 0.0f || !Options.WaitForPawnClass.IsEmpty())
	{
		ArmPendingAction(EPendingReplayAction::Record, Path, Options);
		OutMessage = FString::Printf(TEXT("Recording '%s' %s."), *Path, *UE::InputReplay::Private::DescribePendingStart(Options));
		return true;
	}

	if (!BeginRecordingNow(Path, Options, OutMessage))
	{
		return false;
	}

	OutMessage = FString::Printf(TEXT("Recording to '%s'%s."), *Path,
		Options.DurationSeconds > 0.0f ? *FString::Printf(TEXT(" (auto-stop after %.1fs)"), Options.DurationSeconds) : TEXT(""));
	return true;
}

bool FInputReplayService::BeginRecordingNow(const FString& Path, const FInputReplayStartOptions& Options, FString& OutMessage)
{
	// If exclusive playback already installed a consume-only wrapper, hand the
	// consume duty to the recorder's own wrapper instead: recording on top of a
	// consume-only wrapper would capture hardware events the application never
	// received (recorded above, swallowed below).
	const bool bReapplyConsume = ConsumeOnlyWrapper.IsValid();
	if (bReapplyConsume)
	{
		ClearConsumeRealInput();
	}

	const bool bStarted = Recorder->Start(Path, /*bWriteToFile*/ !Options.bStreamToRequester, OutMessage);

	if (bReapplyConsume)
	{
		ApplyConsumeRealInput();
	}

	if (!bStarted)
	{
		return false;
	}

	ActiveRecordingDurationSeconds = Options.DurationSeconds;

	if (Options.bStreamToRequester)
	{
		// Open the stream: the requester writes the file, so fire begin with the
		// target-authored header line for it to write verbatim.
		bStreamingRecording = true;
		StreamRecordingId = FGuid::NewGuid();
		StreamNextSerial = 0;
		StreamTotalLines = 0;
		bStreamAnyBatches = false;
		PendingStreamLines.Reset();

		const FString HeaderLine = UE::InputReplay::HeaderToJsonLine(Recorder->GetHeader());
		RecordingStreamBeginDelegate.ExecuteIfBound(StreamRecordingId, HeaderLine);
	}

	OutMessage = Path;
	return true;
}

bool FInputReplayService::StopRecording(FString& OutMessage)
{
	if (PendingAction == EPendingReplayAction::Record)
	{
		CancelPendingAction();
		OutMessage = TEXT("Cancelled the pending (delayed) recording.");
		return true;
	}

	if (!Recorder->IsRecording())
	{
		OutMessage = TEXT("Not recording.");
		return false;
	}

	ActiveRecordingDurationSeconds = 0.0f;

	// Stopping the recorder tears down its wrapper; if that wrapper was doing
	// exclusive-playback duty, re-install a dedicated consume-only wrapper so
	// the operator's protection survives the recording stop.
	const bool bReapplyConsume = bConsumeAppliedToRecorderWrapper && Player->IsPlaying();
	bConsumeAppliedToRecorderWrapper = false;

	const FString Path = Recorder->GetFilePath();
	const bool bWasStreaming = bStreamingRecording;
	const int32 StreamedLines = StreamTotalLines;

	// Flush + signal end of stream (if streaming) before tearing the recorder
	// down, so the final frame's events reach the requester.
	EndRecordingStream();

	Recorder->Stop();
	const int32 Events = bWasStreaming ? StreamedLines : Recorder->GetEventCount();

	if (bReapplyConsume)
	{
		ApplyConsumeRealInput();
	}

	OutMessage = bWasStreaming
		? FString::Printf(TEXT("Streamed %d events to the requesting tool."), Events)
		: FString::Printf(TEXT("Wrote %d events to '%s'."), Events, *Path);
	return true;
}

bool FInputReplayService::StartPlayback(const FString& FileName, FString& OutMessage, const FInputReplayStartOptions& Options)
{
	if (PendingAction != EPendingReplayAction::None)
	{
		OutMessage = TEXT("A delayed start is already counting down; stop it first.");
		return false;
	}

	const FString Path = ResolveRecordingPath(FileName, /*bGenerateWhenEmpty*/ false);

	if (Options.DelaySeconds > 0.0f || !Options.WaitForPawnClass.IsEmpty())
	{
		// Load the file NOW so a bad path (e.g. a local path sent to a remote
		// device) fails this command's ack instead of failing silently on the
		// target when the countdown elapses.
		if (!Player->LoadFile(Path, UE::InputReplay::Private::MakePlaybackOptionsFromCVars(), OutMessage))
		{
			return false;
		}
		ArmPendingAction(EPendingReplayAction::Playback, Path, Options);
		OutMessage = FString::Printf(TEXT("Playback of '%s' (%d events) %s."), *Path, Player->GetEventCount(), *UE::InputReplay::Private::DescribePendingStart(Options));
		return true;
	}

	if (!BeginPlaybackNow(Path, OutMessage))
	{
		return false;
	}

	if (UE::InputReplay::Private::CVarConsumeRealInput.GetValueOnGameThread())
	{
		ApplyConsumeRealInput();
	}

	return true;
}

bool FInputReplayService::BeginPlaybackNow(const FString& Path, FString& OutMessage)
{
	const FInputReplayPlayer::FPlaybackOptions PlaybackOptions = UE::InputReplay::Private::MakePlaybackOptionsFromCVars();
	if (!Player->LoadAndPlay(Path, PlaybackOptions, OutMessage))
	{
		return false;
	}

	OutMessage = FString::Printf(TEXT("Playing %d events from '%s'."), Player->GetEventCount(), *Path);
	return true;
}

bool FInputReplayService::StartPlaybackFromMemory(const TArray<uint8>& Bytes, FString& OutMessage, const FInputReplayStartOptions& Options)
{
	if (PendingAction != EPendingReplayAction::None)
	{
		OutMessage = TEXT("A delayed start is already counting down; stop it first.");
		return false;
	}

	// Decode the uploaded bytes as UTF-8 JSONL; the recording never touches disk.
	FString Content;
	if (Bytes.Num() > 0)
	{
		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
		Content.AppendChars(Converted.Get(), Converted.Length());
	}

	const FInputReplayPlayer::FPlaybackOptions PlaybackOptions = UE::InputReplay::Private::MakePlaybackOptionsFromCVars();

	if (Options.DelaySeconds > 0.0f || !Options.WaitForPawnClass.IsEmpty())
	{
		if (!Player->LoadFromContent(Content, TEXT("<uploaded>"), PlaybackOptions, OutMessage))
		{
			return false;
		}
		ArmPendingAction(EPendingReplayAction::Playback, TEXT("<uploaded>"), Options);
		OutMessage = FString::Printf(TEXT("Playback of uploaded recording (%d events) %s."), Player->GetEventCount(), *UE::InputReplay::Private::DescribePendingStart(Options));
		return true;
	}

	if (!Player->LoadFromContent(Content, TEXT("<uploaded>"), PlaybackOptions, OutMessage))
	{
		return false;
	}
	if (!Player->StartLoaded(OutMessage))
	{
		return false;
	}

	if (UE::InputReplay::Private::CVarConsumeRealInput.GetValueOnGameThread())
	{
		ApplyConsumeRealInput();
	}

	OutMessage = FString::Printf(TEXT("Playing %d events from an uploaded recording."), Player->GetEventCount());
	return true;
}

bool FInputReplayService::StopPlayback(FString& OutMessage)
{
	if (PendingAction == EPendingReplayAction::Playback)
	{
		CancelPendingAction();
		OutMessage = TEXT("Cancelled the pending (delayed) playback.");
		return true;
	}

	if (!Player->IsPlaying())
	{
		OutMessage = TEXT("Not playing.");
		return false;
	}

	Player->Stop();
	ClearConsumeRealInput();
	OutMessage = FString::Printf(TEXT("Stopped playback of '%s'."), *Player->GetFilePath());
	return true;
}

FInputReplayStatus FInputReplayService::GetStatus() const
{
	FInputReplayStatus Status;

	if (PendingAction != EPendingReplayAction::None)
	{
		Status.PendingDelayRemainingSeconds = static_cast<float>(GetPendingRemainingSeconds());
		Status.PendingDelayTotalSeconds = PendingOptions.DelaySeconds;
	}

	if (Recorder->IsRecording())
	{
		Status.State = FInputReplayStatus::EState::Recording;
		Status.File = Recorder->GetFilePath();
		Status.ElapsedSeconds = Recorder->GetElapsedSeconds();
		// In stream mode the recorder writes no file, so its EventCount stays 0;
		// the streamed line count is the meaningful figure.
		Status.EventCount = bStreamingRecording ? StreamTotalLines : Recorder->GetEventCount();
		Status.bPipelineSource = Recorder->IsPipelineSourceActive();

		if (ActiveRecordingDurationSeconds > 0.0f)
		{
			Status.AutoStopTotalSeconds = ActiveRecordingDurationSeconds;
			Status.AutoStopRemainingSeconds = FMath::Max(0.0f, ActiveRecordingDurationSeconds - static_cast<float>(Status.ElapsedSeconds));
		}
	}
	else if (Player->IsPlaying())
	{
		Status.State = FInputReplayStatus::EState::Playing;
		Status.File = Player->GetFilePath();
		Status.ElapsedSeconds = Player->GetElapsedSeconds();
		Status.EventCount = Player->GetEventCount();
		Status.EventsDispatched = Player->GetDispatchedCount();
	}
	else if (PendingAction != EPendingReplayAction::None)
	{
		Status.State = (PendingAction == EPendingReplayAction::Record)
			? FInputReplayStatus::EState::PendingRecord
			: FInputReplayStatus::EState::PendingPlayback;
		Status.File = PendingFile;

		if (PendingAction == EPendingReplayAction::Playback)
		{
			// Preloaded at request time, so the count is already known.
			Status.EventCount = Player->GetEventCount();
		}
	}

	return Status;
}

void FInputReplayService::UpdateCountdownOverlay()
{
	const bool bWantOverlay = (PendingAction != EPendingReplayAction::None)
		|| (Recorder->IsRecording() && ActiveRecordingDurationSeconds > 0.0f);

	if (bWantOverlay && !CountdownOverlay.IsValid())
	{
		ShowCountdownOverlay();
	}
	else if (!bWantOverlay && CountdownOverlay.IsValid())
	{
		RemoveCountdownOverlay();
	}
}

void FInputReplayService::ShowCountdownOverlay()
{
	if (GEngine == nullptr || GEngine->GameViewport == nullptr || CountdownOverlay.IsValid())
	{
		return;
	}

	// One widget serves both countdown modes (and the transition between them,
	// e.g. delayed start rolling into a duration-limited recording): the
	// lambdas re-read the service state every frame.
	auto GetRemainingAndTotal = [this](float& OutRemaining, float& OutTotal)
	{
		if (PendingAction != EPendingReplayAction::None)
		{
			OutRemaining = static_cast<float>(GetPendingRemainingSeconds());
			OutTotal = PendingOptions.DelaySeconds;
		}
		else if (Recorder->IsRecording() && ActiveRecordingDurationSeconds > 0.0f)
		{
			OutRemaining = FMath::Max(0.0f, ActiveRecordingDurationSeconds - static_cast<float>(Recorder->GetElapsedSeconds()));
			OutTotal = ActiveRecordingDurationSeconds;
		}
		else
		{
			OutRemaining = 0.0f;
			OutTotal = 0.0f;
		}
	};

	CountdownOverlay =
		SNew(SBox)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Bottom)
		.Padding(FMargin(0.f, 0.f, 0.f, 96.f))
		[
			SNew(SBorder)
			.BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.8f))
			.Padding(FMargin(16.f, 10.f))
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				.HAlign(HAlign_Center)
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(STextBlock)
					.Text_Lambda([this]() -> FText
					{
						const int32 Remaining = FMath::CeilToInt(
							PendingAction != EPendingReplayAction::None
								? GetPendingRemainingSeconds()
								: FMath::Max(0.0, static_cast<double>(ActiveRecordingDurationSeconds) - Recorder->GetElapsedSeconds()));

						switch (PendingAction)
						{
						case EPendingReplayAction::Record:
							return FText::Format(NSLOCTEXT("InputReplay", "CountdownRecordFmt", "Input recording starts in {0}s"), FText::AsNumber(Remaining));
						case EPendingReplayAction::Playback:
							return FText::Format(NSLOCTEXT("InputReplay", "CountdownPlayFmt", "Input playback starts in {0}s"), FText::AsNumber(Remaining));
						default:
							return FText::Format(NSLOCTEXT("InputReplay", "CountdownAutoStopFmt", "Input recording stops in {0}s"), FText::AsNumber(Remaining));
						}
					})
				]

				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.WidthOverride(360.f)
					.HeightOverride(12.f)
					[
						SNew(SProgressBar)
						.Percent_Lambda([this, GetRemainingAndTotal]() -> TOptional<float>
						{
							// Drains toward zero as the countdown elapses.
							float Remaining = 0.0f;
							float Total = 0.0f;
							GetRemainingAndTotal(Remaining, Total);
							return Total > 0.0f ? Remaining / Total : 0.0f;
						})
					]
				]
			]
		];

	GEngine->GameViewport->AddViewportWidgetContent(CountdownOverlay.ToSharedRef(), /*ZOrder*/ 10000);
}

void FInputReplayService::RemoveCountdownOverlay()
{
	if (CountdownOverlay.IsValid())
	{
		if (GEngine != nullptr && GEngine->GameViewport != nullptr)
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(CountdownOverlay.ToSharedRef());
		}
		CountdownOverlay.Reset();
	}
}

void FInputReplayService::ApplyConsumeRealInput()
{
	if (FInputThread::IsRunning())
	{
		UE_LOGF(LogInputReplay, Warning, "Input.Replay.ConsumeRealInputDuringPlayback is not supported while the input thread is running (consumers cannot swallow events); real input will mix into the playback.");
		return;
	}

	// Reuse the recorder's wrapper when one is installed (recording while
	// playing); otherwise install a dedicated consume-only pass-through.
	if (TSharedPtr<FInputReplayRecordingMessageHandler> RecorderWrapper = Recorder->GetDirectWrapper())
	{
		RecorderWrapper->SetConsumeRealInput(true);
		bConsumeAppliedToRecorderWrapper = true;
		return;
	}

	TSharedPtr<GenericApplication> App = FGenericPlatformInputPump::Get().GetApplication();
	if (!App.IsValid())
	{
		return;
	}

	FInputThread::FScopedSuspend Suspend;
	ConsumeOnlyWrapper = MakeShared<FInputReplayRecordingMessageHandler>(App->GetMessageHandler(), App);
	ConsumeOnlyWrapper->SetConsumeRealInput(true);
	App->SetMessageHandler(ConsumeOnlyWrapper.ToSharedRef());
}

void FInputReplayService::ClearConsumeRealInput()
{
	if (bConsumeAppliedToRecorderWrapper)
	{
		if (TSharedPtr<FInputReplayRecordingMessageHandler> RecorderWrapper = Recorder->GetDirectWrapper())
		{
			RecorderWrapper->SetConsumeRealInput(false);
		}
		bConsumeAppliedToRecorderWrapper = false;
	}

	if (ConsumeOnlyWrapper.IsValid())
	{
		TSharedPtr<GenericApplication> App = FGenericPlatformInputPump::Get().GetApplication();
		if (App.IsValid())
		{
			FInputThread::FScopedSuspend Suspend;
			if (&App->GetMessageHandler().Get() == ConsumeOnlyWrapper.Get())
			{
				App->SetMessageHandler(ConsumeOnlyWrapper->GetInnerHandler());
			}
			else
			{
				ConsumeOnlyWrapper->SetConsumeRealInput(false);
				UE_LOGF(LogInputReplay, Warning, "Message handler chain changed during exclusive playback; leaving detached pass-through wrapper in place.");
			}
		}
		ConsumeOnlyWrapper.Reset();
	}
}
