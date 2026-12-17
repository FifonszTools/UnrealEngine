// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DateTime.h"
#include "Misc/Parse.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "RealtimeRecorderLog.h"
#include "RealtimeRecorderSubsystem.h"
#include "RealtimeRecording.h"
#include "Engine/World.h"
#include "RecorderAudioProducer.h"
#include "RecorderSink.h"
#include "RecorderVideoProducer.h"

DEFINE_LOG_CATEGORY(LogRealtimeRecorder);

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		/** Recordings people start from the console, by output name. */
		TMap<FString, TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe>> ConsoleRecordings;

		FString NormalizeConsoleRecordingName(const FString& RawName)
		{
			FString Name = FPaths::GetCleanFilename(RawName);
			if (Name.EndsWith(TEXT(".mp4"), ESearchCase::IgnoreCase))
			{
				Name.LeftChopInline(4);
			}
			return Name;
		}

		UGameViewportClient* FindGameViewportClient(int32 PIEInstance)
		{
			if (GEngine == nullptr)
			{
				return nullptr;
			}
			UGameViewportClient* GameViewportClient = nullptr;
			for (const FWorldContext& Context : GEngine->GetWorldContexts())
			{
				if (Context.GameViewport == nullptr)
				{
					continue;
				}
				if (Context.WorldType == EWorldType::PIE && (PIEInstance == INDEX_NONE || Context.PIEInstance == PIEInstance))
				{
					return Context.GameViewport;
				}
				if (PIEInstance == INDEX_NONE && Context.WorldType == EWorldType::Game)
				{
					GameViewportClient = Context.GameViewport;
				}
			}
			return GameViewportClient;
		}

		void StartCommand(const TArray<FString>& Args)
		{
			const FString Joined = FString::Join(Args, TEXT(" "));
			FRecordingSettings Settings;
			Settings.MaxFrameRecords = 0;
			FString Name = FString::Printf(TEXT("Recording_%s_%s"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")), *FGuid::NewGuid().ToString());
			FParse::Value(*Joined, TEXT("File="), Name);
			Name = NormalizeConsoleRecordingName(Name);
			FParse::Value(*Joined, TEXT("Fps="), Settings.FrameRate);
			FParse::Value(*Joined, TEXT("BitrateKbps="), Settings.VideoBitrateKbps);
			Settings.VideoBitrateKbps = FMath::Clamp(Settings.VideoBitrateKbps, 500, 200000);
			FParse::Value(*Joined, TEXT("MaxSeconds="), Settings.MaxDurationSeconds);
			FMp4SinkOptions Mp4Options;
			FParse::Value(*Joined, TEXT("Fragment="), Mp4Options.FragmentSeconds);
			FString CapturePointName;
			const ECapturePoint CapturePoint = FParse::Value(*Joined, TEXT("CapturePoint="), CapturePointName) && CapturePointName.Equals(TEXT("Rendered"), ESearchCase::IgnoreCase)
				? ECapturePoint::Rendered : ECapturePoint::Presented;
			int32 PIEInstance = INDEX_NONE;
			FParse::Value(*Joined, TEXT("PIEInstance="), PIEInstance);
			bool bAudio = true;
			FParse::Bool(*Joined, TEXT("Audio="), bAudio);
			FString AudioCodecName;
			if (FParse::Value(*Joined, TEXT("AudioCodec="), AudioCodecName))
			{
				Settings.AudioCodec = AudioCodecName.Equals(TEXT("Opus"), ESearchCase::IgnoreCase) ? EAudioCodec::Opus
					: AudioCodecName.Equals(TEXT("AAC"), ESearchCase::IgnoreCase) ? EAudioCodec::AAC : EAudioCodec::Auto;
			}
			for (const FString& Arg : Args)
			{
				constexpr int32 PrefixLen = 6; // "Codec="
				if (Arg.StartsWith(TEXT("Codec="), ESearchCase::IgnoreCase))
				{
					const FString CodecName = Arg.Mid(PrefixLen);
					if (CodecName.Equals(TEXT("VP9"), ESearchCase::IgnoreCase))
					{
						Settings.VideoCodec = EVideoCodec::VP9;
					}
					else if (CodecName.Equals(TEXT("H264"), ESearchCase::IgnoreCase))
					{
						Settings.VideoCodec = EVideoCodec::H264;
					}
				}
			}

			if (ConsoleRecordings.Contains(Name))
			{
				UE_LOGF(LogRealtimeRecorder, Warning, "A recording named %ls is already running", *Name);
				return;
			}
			UGameViewportClient* const ViewportClient = FindGameViewportClient(PIEInstance);
			if (ViewportClient == nullptr)
			{
				UE_LOGF(LogRealtimeRecorder, Error, "Could not start recording: there is no game or PIE viewport");
				return;
			}
			const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealtimeRecordings"));
			TArray<TSharedRef<ISink, ESPMode::ThreadSafe>> Sinks = { MakeMp4Sink(Directory / (Name + TEXT(".mp4")), Mp4Options) };
			FString Error;
			const TSharedRef<IVideoProducer, ESPMode::ThreadSafe> Producer = MakeGameViewportProducer(*ViewportClient, CapturePoint);
			const TSharedPtr<IAudioProducer, ESPMode::ThreadSafe> AudioProducer = bAudio ? MakeSubmixAudioProducer(ViewportClient->GetWorld(), nullptr).ToSharedPtr() : nullptr;
			TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe> Recording;
			if (URealtimeRecorderSubsystem* const Subsystem = GEngine != nullptr ? GEngine->GetEngineSubsystem<URealtimeRecorderSubsystem>() : nullptr)
			{
				const FRealtimeRecordingHandle Handle = Subsystem->StartRecording(Producer, AudioProducer, MoveTemp(Sinks), Settings, Error);
				if (Handle.Id.IsValid())
				{
					Recording = Subsystem->FindRecording(Handle);
				}
			}
			else
			{
				Recording = FRealtimeRecording::Create(Producer, AudioProducer, MoveTemp(Sinks), Settings, Error);
			}
			if (!Recording.IsValid())
			{
				UE_LOGF(LogRealtimeRecorder, Error, "Could not start recording: %ls", *Error);
				return;
			}
			ConsoleRecordings.Add(Name, Recording);
			TWeakPtr<FRealtimeRecording, ESPMode::ThreadSafe> WeakRecording = Recording;
			Recording->AddOnFinalized([Name, WeakRecording](const FRecordingResult&)
			{
				if (TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe>* const Found = ConsoleRecordings.Find(Name))
				{
					if (*Found == WeakRecording.Pin())
					{
						ConsoleRecordings.Remove(Name);
					}
				}
			});
		}

		void StopCommand(const TArray<FString>& Args)
		{
			const FString Joined = FString::Join(Args, TEXT(" "));
			FString Name;
			const bool bOne = FParse::Value(*Joined, TEXT("File="), Name);
			Name = NormalizeConsoleRecordingName(Name);
			for (TPair<FString, TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe>>& Pair : ConsoleRecordings)
			{
				if (!bOne || Pair.Key == Name)
				{
					Pair.Value->Stop(EStopReason::Requested);
				}
			}
		}

		void StatusCommand()
		{
			if (ConsoleRecordings.IsEmpty())
			{
				UE_LOGF(LogRealtimeRecorder, Log, "No console recording is running");
			}
			for (const TPair<FString, TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe>>& Pair : ConsoleRecordings)
			{
				const FRecordingProgress Progress = Pair.Value->GetProgress();
				UE_LOGF(LogRealtimeRecorder, Log, "%ls: %ls %.2f s, accepted %lld, encoded %lld, written %lld, dropped %lld, late slots %lld",
					*Pair.Key, LexToString(Progress.State), Progress.DurationSeconds, Progress.Counters.FramesAccepted, Progress.Counters.FramesEncoded,
					Progress.Counters.FramesWritten, Progress.Counters.FramesDropped, Progress.Counters.LateSlots);
			}
		}

		void RecoverCommand(const TArray<FString>& Args)
		{
			if (Args.IsEmpty())
			{
				UE_LOGF(LogRealtimeRecorder, Warning, "Usage: RealtimeRecorder.Recover <path to .mp4.partial>");
				return;
			}
			FMp4RecoveryResult Result;
			FString Error;
			if (RecoverPartialMp4(Args[0], Result, Error))
			{
				UE_LOGF(LogRealtimeRecorder, Log, "Recovered \"%ls\": %d complete fragments, %lld bytes kept, %lld bytes trimmed",
					*Result.RecoveredPath, Result.CompleteFragments, Result.BytesKept, Result.BytesTrimmed);
			}
			else
			{
				UE_LOGF(LogRealtimeRecorder, Error, "Could not recover: %ls", *Error);
			}
		}

		void StopAllForShutdown()
		{
			// Every stop starts before any is waited for, so they finalize side by side within one bounded window.
			for (TPair<FString, TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe>>& Pair : ConsoleRecordings)
			{
				Pair.Value->Stop(EStopReason::Shutdown);
			}
			for (TPair<FString, TSharedPtr<FRealtimeRecording, ESPMode::ThreadSafe>>& Pair : ConsoleRecordings)
			{
				Pair.Value->StopAndWait(EStopReason::Shutdown);
			}
			ConsoleRecordings.Reset();
		}
	}

	class FRealtimeRecorderModule : public IModuleInterface
	{
	public:
		virtual void StartupModule() override
		{
			IConsoleManager& ConsoleManager = IConsoleManager::Get();
			Commands.Add(ConsoleManager.RegisterConsoleCommand(TEXT("RealtimeRecorder.Start"),
				TEXT("Records the PIE or game viewport to Saved/RealtimeRecordings. Args: File=<name> Fps=<30> BitrateKbps=<12000> Fragment=<0.5> MaxSeconds=<0> Audio=<1|0> AudioCodec=<Auto|AAC|Opus> CapturePoint=<Presented|Rendered> PIEInstance=<n>"),
				FConsoleCommandWithArgsDelegate::CreateStatic(&Private::StartCommand)));
			Commands.Add(ConsoleManager.RegisterConsoleCommand(TEXT("RealtimeRecorder.Stop"),
				TEXT("Stops console recordings and finalizes their files. Args: [File=<name>]"),
				FConsoleCommandWithArgsDelegate::CreateStatic(&Private::StopCommand)));
			Commands.Add(ConsoleManager.RegisterConsoleCommand(TEXT("RealtimeRecorder.Status"),
				TEXT("Logs the console recordings' counters."),
				FConsoleCommandDelegate::CreateStatic(&Private::StatusCommand)));
			Commands.Add(ConsoleManager.RegisterConsoleCommand(TEXT("RealtimeRecorder.Recover"),
				TEXT("Trims an interrupted <file>.mp4.partial to its last complete fragment and renames it to <file>.mp4."),
				FConsoleCommandWithArgsDelegate::CreateStatic(&Private::RecoverCommand)));
			PreExitHandle = FCoreDelegates::OnEnginePreExit.AddStatic(&Private::StopAllForShutdown);
		}

		virtual void ShutdownModule() override
		{
			FCoreDelegates::OnEnginePreExit.Remove(PreExitHandle);
			Private::StopAllForShutdown();
			for (IConsoleObject* Command : Commands)
			{
				IConsoleManager::Get().UnregisterConsoleObject(Command);
			}
			Commands.Reset();
		}

	private:
		TArray<IConsoleObject*> Commands;
		FDelegateHandle PreExitHandle;
	};
}

IMPLEMENT_MODULE(UE::RealtimeRecorder::FRealtimeRecorderModule, RealtimeRecorder);
