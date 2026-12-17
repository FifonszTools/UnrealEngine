// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Ticker.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/GameModeBase.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopedCVar.h"
#include "RealtimeRecorderEditorSubsystem.h"
#include "RealtimeRecorderSubsystem.h"
#include "RealtimeRecording.h"
#include "RecorderSink.h"
#include "RecorderVideoEncoder.h"
#include "RecorderVideoProducer.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Settings/LevelEditorPlaySettings.h"
#include "TextureResource.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::RealtimeRecorder::Tests
{
	constexpr double RecordingTimeoutSeconds = 60.0;
	/** Longer than any WaitUntil inside a latent test, so a wait always ends (and reports) before the framework gives up on it. */
	constexpr double LatentTimeoutSeconds = RecordingTimeoutSeconds + 30.0;

	/** Tickers WaitUntil registered; AfterEach removes any still running, so none outlives the test whose state it reads. */
	TArray<FTSTicker::FDelegateHandle> ActiveWaits;
	FString TestDirectory;

	/** Polls Condition every tick until it holds or TimeoutSeconds pass, then runs Then and completes the latent step. */
	void WaitUntil(TFunction<bool()> Condition, double TimeoutSeconds, TFunction<void(bool bTimedOut)> Then, const FDoneDelegate& Done)
	{
		const double Start = FPlatformTime::Seconds();
		ActiveWaits.Add(FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Condition = MoveTemp(Condition), Then = MoveTemp(Then), Done, Start, TimeoutSeconds](float)
		{
			const bool bTimedOut = FPlatformTime::Seconds() - Start > TimeoutSeconds;
			if (!Condition() && !bTimedOut)
			{
				return true;
			}
			Then(bTimedOut);
			Done.Execute();
			return false;
		})));
	}

	FRealtimeRecordingRequest MakeRequest(const FString& FileName)
	{
		FRealtimeRecordingRequest Request;
		Request.FilePath = TestDirectory / FileName;
		Request.bCaptureAudio = false;
		if (!UE::RealtimeRecorder::HasHardwareH264Encoder())
		{
			Request.Codec = ERealtimeRecordingCodec::VP9;
		}
		return Request;
	}
}

BEGIN_DEFINE_SPEC(FRealtimeRecorderSpec, "System.Media.RealtimeRecorder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

	URealtimeRecorderSubsystem* Recorder = nullptr;
	TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;
	TStrongObjectPtr<UAsyncResultRealtimeRecording> PendingResult;
	FRealtimeRecordingHandle Handle;
	TMap<FString, int32> SavedDebugCVars;

	void SetDebugCVar(const TCHAR* Name, int32 Value)
	{
		if (IConsoleVariable* const Var = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			if (!SavedDebugCVars.Contains(Name))
			{
				SavedDebugCVars.Add(Name, Var->GetInt());
			}
			Var->Set(Value, ECVF_SetByCode);
		}
	}

	void RestoreDebugCVars()
	{
		for (const TPair<FString, int32>& Pair : SavedDebugCVars)
		{
			if (IConsoleVariable* const Var = IConsoleManager::Get().FindConsoleVariable(*Pair.Key))
			{
				Var->Set(Pair.Value, ECVF_SetByCode);
			}
		}
		SavedDebugCVars.Reset();
	}

	void ExpectError(UAsyncResultRealtimeRecording* Result, const TCHAR* Code, const TCHAR* ExpectedDetail = nullptr)
	{
		if (!TestNotNull(TEXT("result"), Result))
		{
			return;
		}
		TestTrue(TEXT("completed at once"), Result->bIsComplete);
		TestTrue(FString::Printf(TEXT("error '%s' starts with %s"), *Result->Error, Code), Result->Error.StartsWith(Code));
		if (ExpectedDetail)
		{
			TestTrue(FString::Printf(TEXT("error '%s' contains %s"), *Result->Error, ExpectedDetail), Result->Error.Contains(ExpectedDetail));
		}
	}

	FRealtimeRecordingRequest MakeRenderTargetRequest(const FString& FileName)
	{
		FRealtimeRecordingRequest Request = UE::RealtimeRecorder::Tests::MakeRequest(FileName);
		Request.Source = ERealtimeRecordingSource::RenderTarget;
		Request.SourceTexture = RenderTarget.Get();
		return Request;
	}

	void CheckFinishedFile(const FRealtimeRecordingResult& Result, double MinSeconds)
	{
		TestEqual(TEXT("state"), Result.State, ERealtimeRecordingState::Finalized);
		TestTrue(FString::Printf(TEXT("%s exists"), *Result.FilePath), IFileManager::Get().FileExists(*Result.FilePath));
		TestTrue(FString::Printf(TEXT("%lld frames written"), Result.FramesWritten), Result.FramesWritten > 0);
		TestTrue(FString::Printf(TEXT("%.2f s recorded"), Result.DurationSeconds), Result.DurationSeconds >= MinSeconds);
		TestFalse(TEXT("video backend reported"), Result.VideoBackend.IsEmpty());
	}

END_DEFINE_SPEC(FRealtimeRecorderSpec)

void FRealtimeRecorderSpec::Define()
{
	using namespace UE::RealtimeRecorder::Tests;

	BeforeEach([this]()
	{
		TestDirectory = FString(TEXT("AutomationTests")) / FGuid::NewGuid().ToString();
		Recorder = GEngine ? GEngine->GetEngineSubsystem<URealtimeRecorderSubsystem>() : nullptr;
		TestNotNull(TEXT("subsystem"), Recorder);
		RenderTarget = TStrongObjectPtr<UTextureRenderTarget2D>(NewObject<UTextureRenderTarget2D>(GetTransientPackage()));
		RenderTarget->RenderTargetFormat = RTF_RGBA8;
		RenderTarget->ClearColor = FLinearColor(0.2f, 0.4f, 0.8f, 1.0f);
		RenderTarget->InitAutoFormat(320, 240);
		RenderTarget->UpdateResourceImmediate(true);
	});

	AfterEach([this]()
	{
		RestoreDebugCVars();
		for (const FTSTicker::FDelegateHandle& Wait : ActiveWaits)
		{
			FTSTicker::RemoveTicker(Wait);
		}
		ActiveWaits.Reset();
		PendingResult.Reset();
		RenderTarget.Reset();
		if (Recorder && !TestDirectory.IsEmpty())
		{
			// Each test owns a fresh GUID directory, including when a latent step fails.
			IFileManager::Get().DeleteDirectory(*(Recorder->GetFileDirectory() / TestDirectory), false, true);
			TestDirectory.Reset();
		}
	});

	Describe(TEXT("BadRequest"), [this]()
	{
		It(TEXT("rejects frame rates outside 1 to 120"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("rate.mp4"));
			Request.MaxDurationSeconds = 1.0;
			Request.FrameRate = 0;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.FrameRate = 121;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
		});

		It(TEXT("rejects absolute paths and paths that leave the folder"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("x.mp4"));
			Request.MaxDurationSeconds = 1.0;
			Request.FilePath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Elsewhere.mp4"));
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.FilePath = TEXT("../Escaped.mp4");
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.FilePath = TEXT("Nested/../../Escaped.mp4");
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.FilePath = TEXT("");
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.FilePath = TEXT("Nested/../");
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.FilePath = TEXT("./");
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
		});

		It(TEXT("rejects a non-MP4 extension"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("clip.mov"));
			Request.MaxDurationSeconds = 1.0;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
		});

		It(TEXT("rejects bitrates, warm-ups, durations and resolutions out of range"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("ranges.mp4"));
			Request.MaxDurationSeconds = 1.0;
			Request.VideoBitrateKbps = 10;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.VideoBitrateKbps = 12000;
			Request.WarmupFrames = -1;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.WarmupFrames = 0;
			Request.MaxResolution = 8;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
			Request.MaxResolution = 0;
			Request.MaxDurationSeconds = -1.0;
			ExpectError(Recorder->Record(Request), TEXT("[BadRequest]"));
		});

		It(TEXT("requires MaxDurationSeconds for Record"), [this]()
		{
			ExpectError(Recorder->Record(MakeRenderTargetRequest(TEXT("noduration.mp4"))), TEXT("[BadRequest]"));
		});
	});

	Describe(TEXT("NotFound"), [this]()
	{
		It(TEXT("rejects a game viewport request without a live Game or PIE world"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRequest(TEXT("noworld.mp4"));
			Request.MaxDurationSeconds = 1.0;
			ExpectError(Recorder->Record(Request), TEXT("[NotFound]"));
			Request.World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
			ExpectError(Recorder->Record(Request), TEXT("[NotFound]"));
		});

		It(TEXT("rejects an unknown editor ViewportId"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRequest(TEXT("noviewport.mp4"));
			Request.Source = ERealtimeRecordingSource::EditorViewport;
			Request.ViewportId = FGuid::NewGuid();
			Request.MaxDurationSeconds = 1.0;
			ExpectError(Recorder->Record(Request), TEXT("[NotFound]"));
		});

		It(TEXT("rejects a missing render target"), [this]()
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("nort.mp4"));
			Request.SourceTexture = nullptr;
			Request.MaxDurationSeconds = 1.0;
			ExpectError(Recorder->Record(Request), TEXT("[NotFound]"));
		});

		It(TEXT("lists the editor world without a game viewport"), [this]()
		{
			const UWorld* const EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
			const TArray<FRealtimeRecorderWorldInfo> Worlds = Recorder->ListWorlds();
			TestTrue(TEXT("editor world listed, not recordable"), Worlds.ContainsByPredicate([EditorWorld](const FRealtimeRecorderWorldInfo& Info)
			{
				return Info.World == EditorWorld && Info.WorldType == EWorldType::Editor && !Info.bHasViewport;
			}));
		});

		It(TEXT("reports unknown handles"), [this]()
		{
			FRealtimeRecordingHandle Unknown;
			Unknown.Id = FGuid::NewGuid();
			ExpectError(Recorder->StopRecording(Unknown), TEXT("[NotFound]"));
			AddExpectedError(TEXT("No recording has this handle"), EAutomationExpectedErrorFlags::Contains, 2);
			Recorder->DiscardRecording(Unknown);
			Recorder->GetProgress(Unknown);
		});
	});

	Describe(TEXT("Unavailable"), [this]()
	{
		It(TEXT("reports when no encoder can open"), [this]()
		{
			SetDebugCVar(TEXT("RealtimeRecorder.Debug.ForceEncoderUnavailable"), 1);
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("noencoder.mp4"));
			Request.MaxDurationSeconds = 1.0;
			ExpectError(Recorder->Record(Request), TEXT("[Unavailable]"), TEXT("ForceEncoderUnavailable"));
		});
	});

	Describe(TEXT("RenderTarget"), [this]()
	{
		LatentIt(TEXT("records a render target with Record"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("rendertarget.mp4"));
			Request.MaxDurationSeconds = 1.5;
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Request));
			WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
			{
				TestFalse(TEXT("timed out"), bTimedOut);
				TestTrue(FString::Printf(TEXT("no error (%s)"), *PendingResult->Error), PendingResult->Error.IsEmpty());
				CheckFinishedFile(PendingResult->Value, 1.0);
				TestEqual(TEXT("stop reason"), PendingResult->Value.StopReason, ERealtimeRecordingStopReason::DurationLimit);
				TestEqual(TEXT("encode size"), PendingResult->Value.EncodeSize, FIntPoint(320, 240));
			}, Done);
		});

		LatentIt(TEXT("scales to MaxResolution keeping the aspect"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			// Like main-view scene capture, change the render resource without changing SizeX/SizeY.
			ENQUEUE_RENDER_COMMAND(RealtimeRecorderTestResize)(
				[Resource = RenderTarget->GameThread_GetRenderTargetResource()](FRHICommandListImmediate&)
				{
					Resource->ClampSize(320, 180);
				});
			RenderTarget->UpdateResourceImmediate(true);
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("scaled.mp4"));
			Request.MaxDurationSeconds = 1.0;
			Request.MaxResolution = 160;
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Request));
			WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
			{
				TestFalse(TEXT("timed out"), bTimedOut);
				TestTrue(FString::Printf(TEXT("no error (%s)"), *PendingResult->Error), PendingResult->Error.IsEmpty());
				TestEqual(TEXT("fixed output size"), PendingResult->Value.EncodeSize, FIntPoint(160, 120));
			}, Done);
		});

		LatentIt(TEXT("discards a recording and deletes its file"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			Handle = Recorder->StartRecording(MakeRenderTargetRequest(TEXT("discarded.mp4")));
			if (!TestTrue(TEXT("started"), Handle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const FString Path = Recorder->GetProgress(Handle).FilePath;
			const double Start = FPlatformTime::Seconds();
			WaitUntil([Start]() { return FPlatformTime::Seconds() - Start > 1.0; }, 5.0, [this, Path, Done](bool)
			{
				Recorder->DiscardRecording(Handle);
				WaitUntil([this]() { return Recorder->GetProgress(Handle).State == ERealtimeRecordingState::Discarded; }, RecordingTimeoutSeconds, [this, Path](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					TestFalse(TEXT("file deleted"), IFileManager::Get().FileExists(*Path));
					TestFalse(TEXT("partial file deleted"), IFileManager::Get().FileExists(*(Path + TEXT(".partial"))));
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("discards a recording that is already finalizing"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			Handle = Recorder->StartRecording(MakeRenderTargetRequest(TEXT("discarded_while_finalizing.mp4")));
			if (!TestTrue(TEXT("started"), Handle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const FString Path = Recorder->GetProgress(Handle).FilePath;
			const double Start = FPlatformTime::Seconds();
			WaitUntil([Start]() { return FPlatformTime::Seconds() - Start > 1.0; }, 5.0, [this, Path, Done](bool)
			{
				PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->StopRecording(Handle));
				Recorder->DiscardRecording(Handle);
				WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this, Path](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					TestEqual(TEXT("state"), Recorder->GetProgress(Handle).State, ERealtimeRecordingState::Discarded);
					TestFalse(TEXT("file deleted"), IFileManager::Get().FileExists(*Path));
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("leaves a recording started with the caller's own sinks to that caller"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			const FString Path = FPaths::ConvertRelativePathToFull(Recorder->GetFileDirectory() / TestDirectory / TEXT("caller_owned.mp4"));
			TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks;
			Sinks.Add(UE::RealtimeRecorder::MakeMp4Sink(Path));
			FString Error;
			UE::RealtimeRecorder::FRecordingSettings Settings;
			if (!UE::RealtimeRecorder::HasHardwareH264Encoder())
			{
				Settings.VideoCodec = UE::RealtimeRecorder::EVideoCodec::VP9;
			}
			Handle = Recorder->StartRecording(UE::RealtimeRecorder::MakeRenderTargetProducer(*RenderTarget), nullptr, MoveTemp(Sinks),
				Settings, Error);
			if (!TestTrue(FString::Printf(TEXT("started (%s)"), *Error), Handle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const double Start = FPlatformTime::Seconds();
			WaitUntil([Start]() { return FPlatformTime::Seconds() - Start > 1.0; }, 5.0, [this, Path, Done](bool)
			{
				ExpectError(Recorder->StopRecording(Handle), TEXT("[BadRequest]"));
				// Both discards below raise: this one while it runs, the other once it is finalized. One expectation counts both.
				AddExpectedError(TEXT("Another system started this recording"), EAutomationExpectedErrorFlags::Contains, 2);
				Recorder->DiscardRecording(Handle);
				const TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording = Recorder->FindRecording(Handle);
				if (!TestTrue(TEXT("still running"), Recording.IsValid()))
				{
					Done.Execute();
					return;
				}
				Recording->Stop(UE::RealtimeRecorder::EStopReason::Requested);
				WaitUntil([this]() { return Recorder->GetProgress(Handle).State == ERealtimeRecordingState::Finalized; }, RecordingTimeoutSeconds, [this, Path](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					Recorder->DiscardRecording(Handle);
					TestTrue(TEXT("the owner's file is kept"), IFileManager::Get().FileExists(*Path));
					IFileManager::Get().Delete(*Path, false, true, true);
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("stops within bounds when the encoder does not return"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			const FString Path = FPaths::ConvertRelativePathToFull(Recorder->GetFileDirectory() / TestDirectory / TEXT("stalled_encoder.mp4"));
			TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks;
			Sinks.Add(UE::RealtimeRecorder::MakeMp4Sink(Path));
			FString Error;
			UE::RealtimeRecorder::FRecordingSettings Settings;
			if (!UE::RealtimeRecorder::HasHardwareH264Encoder())
			{
				Settings.VideoCodec = UE::RealtimeRecorder::EVideoCodec::VP9;
			}
			const TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording = UE::RealtimeRecorder::FRealtimeRecording::Create(
				UE::RealtimeRecorder::MakeRenderTargetProducer(*RenderTarget), MoveTemp(Sinks), Settings, Error);
			if (!TestTrue(FString::Printf(TEXT("started (%s)"), *Error), Recording.IsValid()))
			{
				Done.Execute();
				return;
			}
			WaitUntil([Recording]() { return Recording->GetProgress().Counters.FramesWritten > 0; }, 5.0, [this, Recording, Path, Done](bool)
			{
				// Longer than the 5 s encode-thread join, so the stop must give up on the thread to return before the stall ends.
				SetDebugCVar(TEXT("RealtimeRecorder.Debug.EncodeStallMs"), 8000);
				const int64 AcceptedBeforeStall = Recording->GetProgress().Counters.FramesAccepted;
				const double StallStart = FPlatformTime::Seconds();
				WaitUntil([Recording, AcceptedBeforeStall]() { return Recording->GetProgress().Counters.FramesAccepted > AcceptedBeforeStall; }, 5.0, [this, Recording, Path, StallStart, Done](bool)
				{
					AddExpectedError(TEXT("The encoder did not return"), EAutomationExpectedErrorFlags::Contains, 1);
					const double StopStart = FPlatformTime::Seconds();
					const UE::RealtimeRecorder::FRecordingResult Result = Recording->StopAndWait(UE::RealtimeRecorder::EStopReason::Requested);
					const double StopSeconds = FPlatformTime::Seconds() - StopStart;
					SetDebugCVar(TEXT("RealtimeRecorder.Debug.EncodeStallMs"), 0);
					TestTrue(FString::Printf(TEXT("stopped in %.1f s, before the 8 s stall ended"), StopSeconds), StopSeconds < 7.5);
					TestEqual(TEXT("state"), Result.State, UE::RealtimeRecorder::ERecordingState::Finalized);
					TestTrue(TEXT("warned that the encoder was given up on"), Result.Warnings.ContainsByPredicate([](const FString& Warning)
					{
						return Warning.Contains(TEXT("did not return"));
					}));
					TestTrue(FString::Printf(TEXT("%lld frames kept"), Result.Counters.FramesWritten), Result.Counters.FramesWritten > 0);
					TestTrue(TEXT("the file is finalized"), IFileManager::Get().FileExists(*Path));
					IFileManager::Get().Delete(*Path, false, true, true);
					// The abandoned encode thread returns when the stall ends and releases its hardware session; later tests need it.
					WaitUntil([StallStart]() { return FPlatformTime::Seconds() - StallStart > 9.5; }, 11.0, [](bool) {}, Done);
				}, FDoneDelegate::CreateLambda([]() {}));
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("refuses a second hardware session where sessions share one encoder context"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			if (!UE::RealtimeRecorder::HasHardwareH264Encoder())
			{
				AddInfo(TEXT("Skipping hardware shared-context session test: no hardware H.264 encoder available."));
				Done.Execute();
				return;
			}
			SetDebugCVar(TEXT("RealtimeRecorder.Debug.TreatRHIAsSharedContext"), 1);
			SetDebugCVar(TEXT("RealtimeRecorder.MaxSharedContextHardwareSessions"), 1);
			Handle = Recorder->StartRecording(MakeRenderTargetRequest(TEXT("shared_context_first.mp4")));
			if (!TestTrue(TEXT("the first session opens"), Handle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			FRealtimeRecordingRequest Second = MakeRenderTargetRequest(TEXT("shared_context_second.mp4"));
			Second.MaxDurationSeconds = 1.0;
			ExpectError(Recorder->Record(Second), TEXT("[Unavailable]"), TEXT("MaxSharedContextHardwareSessions"));

			// After the first has recorded a moment it stops; its session is released before its result is delivered, so a
			// recording started on that result opens at once.
			const double FirstStart = FPlatformTime::Seconds();
			const FDoneDelegate OpenThird = FDoneDelegate::CreateLambda([this, Done]()
			{
				FRealtimeRecordingRequest Third = MakeRenderTargetRequest(TEXT("shared_context_third.mp4"));
				Third.MaxDurationSeconds = 1.0;
				// On the first poll after the result arrived, as a caller recording back to back would: one attempt, no retry.
				PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Third));
				TestFalse(FString::Printf(TEXT("a new session opens right after the previous result (%s)"), *PendingResult->Error),
					PendingResult->Error.StartsWith(TEXT("[Unavailable]")));
				WaitUntil([this]() { return PendingResult->bIsComplete; }, 20.0, [this](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					CheckFinishedFile(PendingResult->Value, 0.5);
				}, Done);
			});
			const FDoneDelegate AwaitFirst = FDoneDelegate::CreateLambda([this, OpenThird]()
			{
				WaitUntil([this]() { return PendingResult->bIsComplete; }, 20.0, [this](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					CheckFinishedFile(PendingResult->Value, 0.5);
				}, OpenThird);
			});
			WaitUntil([FirstStart]() { return FPlatformTime::Seconds() - FirstStart > 1.0; }, 5.0, [this](bool)
			{
				PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->StopRecording(Handle));
			}, AwaitFirst);
		});

		LatentIt(TEXT("opens a new session while the previous one is still closing"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			if (!UE::RealtimeRecorder::HasHardwareH264Encoder())
			{
				AddInfo(TEXT("Skipping closing hardware session test: no hardware H.264 encoder available."));
				Done.Execute();
				return;
			}
			// One session at a time; the new recording starts in the same tick as the stop, before the previous session's
			// teardown, and must wait for that session rather than be refused.
			SetDebugCVar(TEXT("RealtimeRecorder.Debug.TreatRHIAsSharedContext"), 1);
			SetDebugCVar(TEXT("RealtimeRecorder.MaxSharedContextHardwareSessions"), 1);
			Handle = Recorder->StartRecording(MakeRenderTargetRequest(TEXT("closing_first.mp4")));
			if (!TestTrue(TEXT("the first session opens"), Handle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const double FirstStart = FPlatformTime::Seconds();
			WaitUntil([FirstStart]() { return FPlatformTime::Seconds() - FirstStart > 1.0; }, 5.0, [this, Done](bool)
			{
				// Wait until at least one frame enters the stalled encoder so the session is held when the next recording opens.
				SetDebugCVar(TEXT("RealtimeRecorder.Debug.EncodeStallMs"), 300);
				const int64 AcceptedBeforeStall = Recorder->GetProgress(Handle).FramesAccepted;
				WaitUntil([this, AcceptedBeforeStall]() { return Recorder->GetProgress(Handle).FramesAccepted > AcceptedBeforeStall; }, 5.0, [this](bool)
				{
					const TStrongObjectPtr<UAsyncResultRealtimeRecording> FirstResult(Recorder->StopRecording(Handle));
					FRealtimeRecordingRequest Next = MakeRenderTargetRequest(TEXT("closing_second.mp4"));
					Next.MaxDurationSeconds = 1.0;
					const double OpenStart = FPlatformTime::Seconds();
					PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Next));
					const double OpenSeconds = FPlatformTime::Seconds() - OpenStart;
					SetDebugCVar(TEXT("RealtimeRecorder.Debug.EncodeStallMs"), 0);
					TestTrue(FString::Printf(TEXT("the open waited for the closing session (%.2f s)"), OpenSeconds), OpenSeconds > 0.05);
					TestFalse(FString::Printf(TEXT("opens after waiting %.2f s for the closing session (%s)"), OpenSeconds, *PendingResult->Error),
						PendingResult->Error.StartsWith(TEXT("[Unavailable]")));
				}, FDoneDelegate::CreateLambda([this, Done]()
				{
					WaitUntil([this]() { return PendingResult->bIsComplete; }, 20.0, [this](bool bTimedOut)
					{
						TestFalse(TEXT("timed out"), bTimedOut);
						CheckFinishedFile(PendingResult->Value, 0.5);
					}, Done);
				}));
			}, FDoneDelegate::CreateLambda([]() {}));
		});
	});

	Describe(TEXT("ProvidedTiming"), [this]()
	{
		It(TEXT("rejects paced waits with WallClock and accepts them with provided VP9 timestamps"), [this]()
		{
			TSharedRef<UE::RealtimeRecorder::FPushVideoProducer, ESPMode::ThreadSafe> PushProducer =
				MakeShared<UE::RealtimeRecorder::FPushVideoProducer, ESPMode::ThreadSafe>(FIntPoint(320, 240), TEXT("TestPushProducer"));
			const FString Path = FPaths::ConvertRelativePathToFull(Recorder->GetFileDirectory() / TestDirectory / TEXT("push_wait_bad.mp4"));
			FString Error;

			UE::RealtimeRecorder::FRecordingSettings WallClockSettings;
			WallClockSettings.TimingMode = UE::RealtimeRecorder::ETimingMode::WallClock;
			WallClockSettings.PushWaitTimeoutSeconds = 1.0;
			TestFalse(TEXT("rejected with WallClock"), UE::RealtimeRecorder::FRealtimeRecording::Create(
				PushProducer, { UE::RealtimeRecorder::MakeMp4Sink(Path) }, WallClockSettings, Error).IsValid());
			TestTrue(FString::Printf(TEXT("BadRequest error (%s)"), *Error), Error.StartsWith(TEXT("[BadRequest]")));

			UE::RealtimeRecorder::FRecordingSettings CpuSinkSettings;
			CpuSinkSettings.VideoCodec = UE::RealtimeRecorder::EVideoCodec::VP9;
			CpuSinkSettings.TimingMode = UE::RealtimeRecorder::ETimingMode::Provided;
			CpuSinkSettings.PushWaitTimeoutSeconds = 1.0;
			auto Recording = UE::RealtimeRecorder::FRealtimeRecording::Create(
				PushProducer, { UE::RealtimeRecorder::MakeMp4Sink(Path) }, CpuSinkSettings, Error);
			if (TestTrue(FString::Printf(TEXT("paced VP9 opens (%s)"), *Error), Recording.IsValid()))
			{
				Recording->DiscardAndWait();
			}
		});

		using UE::RealtimeRecorder::EVideoCodec;
		enum class EBurst { Stalled, Realtime, StopWhilePaced, SlowDrain, BlockedTeardown, RecoverPartial, LateFlushError, BlockedFlush };
		auto TestPushBurst = [this](EVideoCodec Codec, EBurst Burst, const FDoneDelegate& Done)
		{
			if (Codec == EVideoCodec::H264 && !UE::RealtimeRecorder::HasHardwareH264Encoder())
			{
				AddInfo(TEXT("Skipping ProvidedTiming lossless wait test: requires an RHI video encoder."));
				Done.Execute();
				return;
			}

			const int32 NumFrames = Burst == EBurst::Stalled ? 16 : 3;
			static constexpr uint64 BaseEngineFrame = 1000;
			// Leave more than five seconds of work even if encoding overlaps the two-second readback drain.
			const int32 StallMs = Burst == EBurst::SlowDrain ? 2500 : 60;
			const FString Path = FPaths::ConvertRelativePathToFull(Recorder->GetFileDirectory() / TestDirectory /
				(Codec == EVideoCodec::VP9 ? TEXT("provided_vp9_stalled.mp4") : TEXT("provided_stalled.mp4")));
			IFileManager::Get().Delete(*Path, false, true, true);

			UE::RealtimeRecorder::FRecordingSettings Settings;
			Settings.FrameRate = 30;
			Settings.TimingMode = UE::RealtimeRecorder::ETimingMode::Provided;
			Settings.PushWaitTimeoutSeconds = Burst == EBurst::Realtime ? 0.0 : 5.0;
			Settings.EncodeSize = FIntPoint(320, 240);
			Settings.VideoCodec = Codec;

			TSharedRef<UE::RealtimeRecorder::FPushVideoProducer, ESPMode::ThreadSafe> PushProducer =
				MakeShared<UE::RealtimeRecorder::FPushVideoProducer, ESPMode::ThreadSafe>(FIntPoint(320, 240), TEXT("TestPushProducer"));
			TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks;
			Sinks.Add(UE::RealtimeRecorder::MakeMp4Sink(Path));

			Settings.TestEncodeDelayMs = MakeShared<std::atomic<int32>>(StallMs);
			const bool bFlushTimeout = Burst == EBurst::LateFlushError || Burst == EBurst::BlockedFlush;
			TSharedPtr<FEventRef> ReleaseFlush;
			if (bFlushTimeout)
			{
				ReleaseFlush = MakeShared<FEventRef>();
				Settings.TestFlushOverride = [Burst, ReleaseFlush](FString& Error)
				{
					(*ReleaseFlush)->Wait(FTimespan::FromSeconds(20));
					if (Burst == EBurst::LateFlushError)
					{
						Error = TEXT("injected late flush failure");
						return false;
					}
					return true;
				};
				if (Burst == EBurst::LateFlushError)
				{
					const TSharedRef<FEventRef> FlushReturned = MakeShared<FEventRef>();
					Settings.TestBeforeEncoderTeardown = [FlushReturned]() { (*FlushReturned)->Trigger(); };
					Settings.TestAfterSinksClosed = [ReleaseFlush, FlushReturned]()
					{
						(*ReleaseFlush)->Trigger();
						(*FlushReturned)->Wait(FTimespan::FromSeconds(5));
					};
				}
			}
			TSharedPtr<FEventRef> ReleaseTeardown;
			if (Burst == EBurst::BlockedTeardown)
			{
				ReleaseTeardown = MakeShared<FEventRef>();
				Settings.TestBeforeEncoderTeardown = [ReleaseTeardown]()
				{
					// Only the test can release the simulated driver call. Bound it even if the test fails.
					(*ReleaseTeardown)->Wait(FTimespan::FromSeconds(15));
				};
			}
			if (Burst == EBurst::SlowDrain)
			{
				Settings.TestEncodeJoinWaitSeconds = MakeShared<std::atomic<double>>(0.0);
			}

			FString Error;
			const TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording =
				UE::RealtimeRecorder::FRealtimeRecording::Create(PushProducer, MoveTemp(Sinks), Settings, Error);
			if (!TestTrue(FString::Printf(TEXT("started (%s)"), *Error), Recording.IsValid()))
			{
				Done.Execute();
				return;
			}

			FTextureRenderTargetResource* const RTResource = RenderTarget->GameThread_GetRenderTargetResource();
			if (!TestNotNull(TEXT("render target resource"), RTResource))
			{
				Recording->DiscardAndWait();
				Done.Execute();
				return;
			}

			struct FPushState
			{
				int32 AcceptedCount = 0;
				double TotalWaitedSeconds = 0.0;
				double MaxWaitedSeconds = 0.0;
			};
			const TSharedRef<FPushState> State = MakeShared<FPushState>();

			// Push all frames back-to-back on the render thread to exercise pipelined GPU copies
			// and encode-queue backpressure.
			for (int32 Index = 0; Index < NumFrames; ++Index)
			{
				const double SampleSeconds = static_cast<double>(Index) / 30.0;
				const uint64 EngineFrame = BaseEngineFrame + static_cast<uint64>(Index);
				ENQUEUE_RENDER_COMMAND(RealtimeRecorderTestPushFrame)(
					[PushProducer, RTResource, State, SampleSeconds, EngineFrame](FRHICommandListImmediate&)
					{
						UE::RealtimeRecorder::FFrameTiming Timing;
						Timing.CaptureSeconds = FPlatformTime::Seconds();
						Timing.EngineFrame = EngineFrame;
						Timing.SampleSeconds = SampleSeconds;
						double WaitedSeconds = 0.0;
						if (PushProducer->Push_RenderThread(RTResource->GetRenderTargetTexture(), FIntRect(0, 0, 320, 240), Timing, &WaitedSeconds)
							== UE::RealtimeRecorder::EPushFrameResult::Accepted)
						{
							++State->AcceptedCount;
						}
						State->TotalWaitedSeconds += WaitedSeconds;
						State->MaxWaitedSeconds = FMath::Max(State->MaxWaitedSeconds, WaitedSeconds);
					});
			}

			// Short bursts deliberately queue Stop immediately behind pushes, before flushing.
			if (Burst == EBurst::Stalled)
			{
				FlushRenderingCommands();
			}
			if (bFlushTimeout)
			{
				AddExpectedMessage(TEXT("The encoder did not return"), ELogVerbosity::Warning);
				if (Burst == EBurst::LateFlushError)
				{
					AddExpectedMessage(TEXT("Video encoder flush failed: injected late flush failure"), ELogVerbosity::Warning);
				}
			}
			if (ReleaseTeardown)
			{
				AddExpectedMessage(TEXT("The encoder session did not close"), ELogVerbosity::Warning);
				Recording->Stop(UE::RealtimeRecorder::EStopReason::Shutdown);
			}
			const UE::RealtimeRecorder::FRecordingResult Result = Recording->StopAndWait(UE::RealtimeRecorder::EStopReason::Requested);
			if (ReleaseTeardown)
			{
				TestEqual(TEXT("shutdown owns the stop"), Result.StopReason, UE::RealtimeRecorder::EStopReason::Shutdown);
				TestTrue(TEXT("session close timed out after flushing"), Result.Warnings.ContainsByPredicate([](const FString& Warning)
				{
					return Warning.Contains(TEXT("encoder session did not close"));
				}));
				TestFalse(TEXT("no unfinished output"), IFileManager::Get().FileExists(*(Path + TEXT(".partial"))));
			}
			if (bFlushTimeout)
			{
				if (Burst == EBurst::BlockedFlush)
				{
					(*ReleaseFlush)->Trigger();
				}
				TestEqual(TEXT("interrupted flush fails the recording"), Result.State, UE::RealtimeRecorder::ERecordingState::Failed);
				const TCHAR* Expected = Burst == EBurst::LateFlushError ? TEXT("injected late flush failure") : TEXT("flush timed out");
				TestTrue(FString::Printf(TEXT("flush diagnostic (%s)"), *Result.Error), Result.Error.Contains(Expected));
			}
			else
			{
				TestEqual(TEXT("state"), Result.State, UE::RealtimeRecorder::ERecordingState::Finalized);
				TestTrue(FString::Printf(TEXT("no error (%s)"), *Result.Error), Result.Error.IsEmpty());
			}
			TestEqual(TEXT("all pushes accepted"), State->AcceptedCount, NumFrames);
			if (Burst == EBurst::SlowDrain)
			{
				const double JoinSeconds = Settings.TestEncodeJoinWaitSeconds->load();
				TestTrue(FString::Printf(TEXT("encoder join kept waiting beyond five seconds (%.3f s)"), JoinSeconds), JoinSeconds > 5.0);
			}
			TestEqual(TEXT("FramesAccepted"), Result.Counters.FramesAccepted, static_cast<int64>(NumFrames));
			TestEqual(TEXT("FramesDropped"), Result.Counters.FramesDropped, static_cast<int64>(0));
			TestEqual(TEXT("PushWaitTimeouts"), Result.Counters.PushWaitTimeouts, static_cast<int64>(0));
			TestEqual(TEXT("FramesWritten"), Result.Counters.FramesWritten, static_cast<int64>(NumFrames));
			if (Burst == EBurst::Stalled)
			{
				TestTrue(FString::Printf(TEXT("encode-queue backpressure waited (max %.3f s, total %.3f s)"), State->MaxWaitedSeconds, State->TotalWaitedSeconds),
					State->MaxWaitedSeconds >= 0.04);
			}
			else
			{
				TestEqual(TEXT("no wait with available staging slots"), State->TotalWaitedSeconds, 0.0);
			}

			const TArray<UE::RealtimeRecorder::FFrameRecord> Records = Recording->GetFrameRecords();
			TestEqual(TEXT("frame record count"), Records.Num(), NumFrames);
			for (int32 Index = 0; Index < Records.Num(); ++Index)
			{
				TestEqual(TEXT("contiguous frame index"), Records[Index].FrameIndex, Index);
				TestEqual(FString::Printf(TEXT("frame %d engine frame"), Index), Records[Index].EngineFrame, BaseEngineFrame + static_cast<uint64>(Index));
				if (Index > 0)
				{
					TestTrue(FString::Printf(TEXT("frame %d presentation time increases"), Index), Records[Index].PresentationTime > Records[Index - 1].PresentationTime);
				}
			}
			TestTrue(TEXT("mp4 exists"), IFileManager::Get().FileExists(*Path));
			TestTrue(TEXT("mp4 is non-empty"), IFileManager::Get().FileSize(*Path) > 0);
			if (Burst == EBurst::RecoverPartial)
			{
				// Simulate interruption in the next moof after a real, complete VP9 fragment.
				const FString Partial = Path + TEXT(".partial");
				const int64 CompleteSize = IFileManager::Get().FileSize(*Path);
				TestTrue(TEXT("stage partial"), IFileManager::Get().Move(*Partial, *Path));
				const TArray<uint8> IncompleteMoof = { 0, 0, 0, 32, 'm', 'o', 'o', 'f' };
				TestTrue(TEXT("append truncated fragment"), FFileHelper::SaveArrayToFile(IncompleteMoof, *Partial, &IFileManager::Get(), FILEWRITE_Append));
				UE::RealtimeRecorder::FMp4RecoveryResult Recovery;
				const bool bRecovered = UE::RealtimeRecorder::RecoverPartialMp4(Partial, Recovery, Error);
				TestTrue(FString::Printf(TEXT("recovered (%s)"), *Error), bRecovered);
				TestTrue(TEXT("complete fragment kept"), Recovery.CompleteFragments > 0);
				TestEqual(TEXT("only incomplete fragment trimmed"), Recovery.BytesTrimmed, static_cast<int64>(IncompleteMoof.Num()));
				TestEqual(TEXT("original size restored"), IFileManager::Get().FileSize(*Path), CompleteSize);
				TestFalse(TEXT("partial renamed"), IFileManager::Get().FileExists(*Partial));
			}
			IFileManager::Get().Delete(*Path, false, true, true);
			if (ReleaseTeardown)
			{
				TWeakPtr<UE::RealtimeRecorder::FRealtimeRecording> WeakRecording = Recording;
				WaitUntil([WeakRecording]() { return !WeakRecording.IsValid(); }, 5.0, [this, ReleaseTeardown](bool bTimedOut)
				{
					TestFalse(TEXT("recording released while session teardown is still blocked"), bTimedOut);
					(*ReleaseTeardown)->Trigger();
				}, Done);
				return;
			}
			Done.Execute();
		};

		LatentIt(TEXT("delivers every pushed frame in order without drops when the encoder stalls"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::H264, EBurst::Stalled, Done);
		});

		LatentIt(TEXT("drains pipelined VP9 readbacks in order when the encoder stalls"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::Stalled, Done);
		});

		LatentIt(TEXT("keeps paced VP9 frames when a slow drain makes progress"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::SlowDrain, Done);
		});

		LatentIt(TEXT("reports a flush error returned after the join deadline"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::LateFlushError, Done);
		});

		LatentIt(TEXT("retains written frames but fails when flush is still blocked at publication"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::BlockedFlush, Done);
		});

		LatentIt(TEXT("recovers complete VP9 fragments after an interrupted write"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::RecoverPartial, Done);
		});

		LatentIt(TEXT("finalizes on shutdown while encoder teardown is blocked"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::BlockedTeardown, Done);
		});

		LatentIt(TEXT("accepts three realtime VP9 frames back to back and drains on stop"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::Realtime, Done);
		});

		LatentIt(TEXT("drains paced VP9 pushes queued before stop"), FTimespan::FromSeconds(LatentTimeoutSeconds), [TestPushBurst](const FDoneDelegate& Done)
		{
			TestPushBurst(EVideoCodec::VP9, EBurst::StopWhilePaced, Done);
		});
	});

	Describe(TEXT("PIE"), [this]()
	{
		LatentBeforeEach(FTimespan::FromSeconds(120.0), [this](const FDoneDelegate& Done)
		{
			ULevelEditorPlaySettings* const Settings = DuplicateObject(GetDefault<ULevelEditorPlaySettings>(), GetTransientPackage());
			Settings->SetPlayNetMode(EPlayNetMode::PIE_Standalone);
			Settings->SetPlayNumberOfClients(1);
			FRequestPlaySessionParams Params;
			Params.WorldType = EPlaySessionWorldType::PlayInEditor;
			Params.EditorPlaySettings = Settings;
			Params.GameModeOverride = AGameModeBase::StaticClass();
			GEditor->RequestPlaySession(Params);
			const uint64 StartFrame = GFrameCounter;
			WaitUntil([StartFrame]() { return GEditor->PlayWorld != nullptr && GFrameCounter > StartFrame + 30; }, 110.0, [this](bool bTimedOut)
			{
				TestFalse(TEXT("PIE started"), bTimedOut);
			}, Done);
		});

		LatentAfterEach(FTimespan::FromSeconds(60.0), [this](const FDoneDelegate& Done)
		{
			if (GEditor->PlayWorld != nullptr)
			{
				GEditor->RequestEndPlayMap();
			}
			WaitUntil([]() { return GEditor->PlayWorld == nullptr; }, 50.0, [this](bool bTimedOut)
			{
				TestFalse(TEXT("PIE ended"), bTimedOut);
			}, Done);
		});

		LatentIt(TEXT("records the PIE game viewport and reports the encoder backend"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			FRealtimeRecordingRequest Request = MakeRequest(TEXT("pie.mp4"));
			Request.World = GEditor->PlayWorld;
			Request.bCaptureAudio = true;
			Request.MaxDurationSeconds = 2.0;
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Request));
			WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
			{
				TestFalse(TEXT("timed out"), bTimedOut);
				TestTrue(FString::Printf(TEXT("no error (%s)"), *PendingResult->Error), PendingResult->Error.IsEmpty());
				CheckFinishedFile(PendingResult->Value, 1.5);
				TestFalse(TEXT("audio backend reported"), PendingResult->Value.AudioBackend.IsEmpty());
				AddInfo(FString::Printf(TEXT("video backend %s, audio backend %s, %lld frames"), *PendingResult->Value.VideoBackend,
					*PendingResult->Value.AudioBackend, PendingResult->Value.FramesWritten));
			}, Done);
		});

		LatentIt(TEXT("lists the PIE world"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
		{
			const TArray<FRealtimeRecorderWorldInfo> Worlds = Recorder->ListWorlds();
			TestTrue(TEXT("PIE world listed with a viewport"), Worlds.ContainsByPredicate([](const FRealtimeRecorderWorldInfo& Info)
			{
				return Info.World == GEditor->PlayWorld && Info.bHasViewport && Info.PIEInstance != INDEX_NONE;
			}));
			Done.Execute();
		});

		LatentIt(TEXT("stops with ViewportClosed when PIE ends"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			FRealtimeRecordingRequest Request = MakeRequest(TEXT("closed.mp4"));
			Request.World = GEditor->PlayWorld;
			Request.MaxDurationSeconds = 30.0;
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Request));
			const double Start = FPlatformTime::Seconds();
			WaitUntil([Start]() { return FPlatformTime::Seconds() - Start > 1.5; }, 5.0, [this, Done](bool)
			{
				GEditor->RequestEndPlayMap();
				WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					TestEqual(TEXT("stop reason"), PendingResult->Value.StopReason, ERealtimeRecordingStopReason::ViewportClosed);
					CheckFinishedFile(PendingResult->Value, 1.0);
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("runs two recordings at once, each with its own encoder session"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			// Hardware acceptance runs require two free encoder sessions on the test machine.
			const bool bTestHardwareH264 = FParse::Param(FCommandLine::Get(), TEXT("RealtimeRecorderTestHardwareConcurrency"));
			if (bTestHardwareH264 && !TestTrue(TEXT("hardware H.264 encoder available"), UE::RealtimeRecorder::HasHardwareH264Encoder()))
			{
				Done.Execute();
				return;
			}
			FRealtimeRecordingRequest First;
			First.FilePath = TestDirectory / TEXT("concurrent_presented.mp4");
			First.World = GEditor->PlayWorld;
			First.Codec = bTestHardwareH264 ? ERealtimeRecordingCodec::H264 : ERealtimeRecordingCodec::VP9;
			First.bCaptureAudio = false;
			First.FrameRate = 10;
			First.MaxResolution = 480;
			First.MaxDurationSeconds = 2.0;
			FRealtimeRecordingRequest Second = First;
			Second.FilePath = TestDirectory / TEXT("concurrent_rendered.mp4");
			Second.CapturePoint = ERealtimeRecordingCapturePoint::Rendered;

			const FScopedCVar<int32> SessionCap(TEXT("RealtimeRecorder.MaxSharedContextHardwareSessions"), 0);
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(First));
			TStrongObjectPtr<UAsyncResultRealtimeRecording> SecondResult(Recorder->Record(Second));
			WaitUntil([this, SecondResult]() { return PendingResult->bIsComplete && SecondResult->bIsComplete; }, RecordingTimeoutSeconds, [this, SecondResult](bool bTimedOut)
			{
				TestFalse(TEXT("timed out"), bTimedOut);
				TestTrue(FString::Printf(TEXT("presented recording succeeded (%s)"), *PendingResult->Error), PendingResult->Error.IsEmpty());
				TestTrue(FString::Printf(TEXT("rendered recording succeeded (%s)"), *SecondResult->Error), SecondResult->Error.IsEmpty());
				CheckFinishedFile(PendingResult->Value, 1.5);
				CheckFinishedFile(SecondResult->Value, 1.5);
			}, Done);
		});

		LatentIt(TEXT("shares output path reservation between console and subsystem starts"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			FRealtimeRecordingRequest SubRequest = MakeRequest(TEXT("console_overlap.mp4"));
			SubRequest.World = GEditor->PlayWorld;
			const FString ConsoleName = FGuid::NewGuid().ToString();
			SubRequest.FilePath = ConsoleName + TEXT(".mp4");
			SubRequest.MaxDurationSeconds = 0.0;
			const FRealtimeRecordingHandle RecHandle = Recorder->StartRecording(SubRequest);
			if (!TestTrue(TEXT("subsystem recording started"), RecHandle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const int32 CountBefore = Recorder->ListRecordings().Num();
			AddExpectedError(TEXT("A running recording already writes"), EAutomationExpectedErrorFlags::Contains, 1);
			TestTrue(TEXT("RealtimeRecorder.Start command executed"),
				GEngine->Exec(GEditor->PlayWorld, *FString::Printf(TEXT("RealtimeRecorder.Start File=%s Fps=30 MaxSeconds=5"), *ConsoleName)));
			TestEqual(TEXT("console start on same path was rejected"), Recorder->ListRecordings().Num(), CountBefore);
			Recorder->DiscardRecording(RecHandle);
			WaitUntil([this, RecHandle]() { return Recorder->GetProgress(RecHandle).State == ERealtimeRecordingState::Discarded; },
				RecordingTimeoutSeconds, [this](bool bTimedOut) { TestFalse(TEXT("discard timed out"), bTimedOut); }, Done);
		});
	});

	Describe(TEXT("EditorViewport"), [this]()
	{
		LatentIt(TEXT("lists and records the level editor viewport"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			URealtimeRecorderEditorSubsystem* const EditorRecorder = GEditor->GetEditorSubsystem<URealtimeRecorderEditorSubsystem>();
			const TArray<FRealtimeRecorderEditorViewport> Viewports = EditorRecorder->ListEditorViewports();
			const FRealtimeRecorderEditorViewport* const Level = Viewports.FindByPredicate([](const FRealtimeRecorderEditorViewport& Viewport)
			{
				return Viewport.Kind == ERealtimeRecorderViewportKind::LevelEditor && Viewport.Size.X > 0;
			});
			if (!TestNotNull(TEXT("a level viewport is listed"), Level))
			{
				Done.Execute();
				return;
			}
			TestTrue(FString::Printf(TEXT("display name '%s'"), *Level->DisplayName), Level->DisplayName.StartsWith(TEXT("Level Viewport")));
			TestTrue(TEXT("no asset path for a level viewport"), Level->AssetPath.IsEmpty());
			TestTrue(TEXT("ids are stable"), EditorRecorder->ListEditorViewports().ContainsByPredicate([Id = Level->ViewportId](const FRealtimeRecorderEditorViewport& Viewport)
			{
				return Viewport.ViewportId == Id;
			}));
			FRealtimeRecordingRequest Request = MakeRequest(TEXT("leveleditor.mp4"));
			Request.Source = ERealtimeRecordingSource::EditorViewport;
			Request.ViewportId = Level->ViewportId;
			Request.MaxDurationSeconds = 3.5;
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Request));
			WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
			{
				TestFalse(TEXT("timed out"), bTimedOut);
				TestTrue(FString::Printf(TEXT("no error (%s)"), *PendingResult->Error), PendingResult->Error.IsEmpty());
				CheckFinishedFile(PendingResult->Value, 1.0);
			}, Done);
		});
	});

	Describe(TEXT("Regressions"), [this]()
	{
		LatentIt(TEXT("delivers the final result after a shutdown wait times out"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			using namespace UE::RealtimeRecorder;
			const FString Path = Recorder->GetFileDirectory() / TestDirectory / TEXT("shutdown.mp4");
			const TSharedRef<FEventRef> Release = MakeShared<FEventRef>();
			FRecordingSettings Settings;
			Settings.VideoCodec = EVideoCodec::VP9;
			Settings.TestStopWaitSeconds = 0.05;
			Settings.TestBeforeEncoderTeardown = [Release]() { (*Release)->Wait(FTimespan::FromSeconds(15)); };
			FString Error;
			const TSharedPtr<FRealtimeRecording> Recording = FRealtimeRecording::Create(
				MakeRenderTargetProducer(*RenderTarget), { MakeMp4Sink(Path) }, Settings, Error);
			if (!TestTrue(FString::Printf(TEXT("started (%s)"), *Error), Recording.IsValid()))
			{
				Done.Execute();
				return;
			}

			WaitUntil([Recording]() { return Recording->GetProgress().Counters.FramesWritten >= 3; }, 5.0,
				[this, Recording, Release, Path, Done](bool bTimedOut)
			{
				TestFalse(TEXT("frames delivered before shutdown"), bTimedOut);
				AddExpectedError(TEXT("waiting for finalization. Output is still in use."), EAutomationExpectedErrorFlags::Contains, 1);
				const FRecordingResult Pending = Recording->StopAndWait(EStopReason::Shutdown);
				TestEqual(TEXT("timeout is nonterminal"), Pending.State, ERecordingState::Finalizing);
				TestFalse(TEXT("caller received timeout detail"), Pending.Error.IsEmpty());
				FMp4RecoveryResult Recovery;
				FString RecoveryError;
				TestFalse(TEXT("pending output remains reserved"), RecoverPartialMp4(Path + TEXT(".partial"), Recovery, RecoveryError));
				TestTrue(TEXT("recovery rejected by reservation"), RecoveryError.Contains(TEXT("already active")));

				// A late notification must never touch the fixture or its output directory after cleanup.
				struct FNotification
				{
					FRecordingResult Result;
					bool bGameThread = false;
					std::atomic<bool> bReceived{ false };
				};
				const TSharedRef<FNotification> Notification = MakeShared<FNotification>();
				Recording->AddOnFinalized([Notification](const FRecordingResult& Result)
				{
					Notification->Result = Result;
					Notification->bGameThread = IsInGameThread();
					Notification->bReceived.store(true);
				});
				(*Release)->Trigger();
				WaitUntil([Notification]() { return Notification->bReceived.load(); }, RecordingTimeoutSeconds,
					[this, Path, Notification](bool bMissing)
				{
					if (TestFalse(TEXT("final notification received"), bMissing))
					{
						const FRecordingResult& Result = Notification->Result;
						TestTrue(TEXT("game thread callback"), Notification->bGameThread);
						TestEqual(TEXT("finalized after timeout"), Result.State, ERecordingState::Finalized);
						TestEqual(TEXT("shutdown reason preserved"), Result.StopReason, EStopReason::Shutdown);
						TestTrue(TEXT("timeout did not poison final result"), Result.Error.IsEmpty());
						TestTrue(TEXT("finished file published"), IFileManager::Get().FileSize(*Path) > 0);
					}
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("excludes source warmup from the requested duration"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("warmup.mp4"));
			Request.WarmupFrames = 90;
			Request.MaxDurationSeconds = 0.75;
			PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->Record(Request));
			WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
			{
				TestFalse(TEXT("timed out"), bTimedOut);
				CheckFinishedFile(PendingResult->Value, 0.5);
			}, Done);
		});

		LatentIt(TEXT("protects a direct writer from discard of an older handle"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			FRealtimeRecordingRequest Request = MakeRenderTargetRequest(TEXT("reused.mp4"));
			Request.MaxDurationSeconds = 0.5;
			Handle = Recorder->StartRecording(Request);
			if (!TestTrue(TEXT("initial recording started"), Handle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const FString Path = Recorder->GetProgress(Handle).FilePath;
			WaitUntil([this]() { return Recorder->GetProgress(Handle).State == ERealtimeRecordingState::Finalized; }, RecordingTimeoutSeconds, [this, Path, Done](bool bTimedOut)
			{
				using namespace UE::RealtimeRecorder;
				if (!TestFalse(TEXT("first recording finalized"), bTimedOut))
				{
					Done.Execute();
					return;
				}
				FRecordingSettings Settings;
				Settings.VideoCodec = EVideoCodec::VP9;
				Settings.MaxFrameRecords = 1;
				FString Error;
				const TSharedPtr<FRealtimeRecording> Writer = FRealtimeRecording::Create(MakeRenderTargetProducer(*RenderTarget), { MakeMp4Sink(Path) }, Settings, Error);
				if (!TestTrue(FString::Printf(TEXT("started direct writer (%s)"), *Error), Writer.IsValid()))
				{
					Done.Execute();
					return;
				}
				WaitUntil([Writer]() { return Writer->GetProgress().Counters.FramesWritten >= 3; }, 5.0, [this, Writer, Path](bool bTimedOut)
				{
					TestFalse(TEXT("wrote beyond index capacity"), bTimedOut);
					const FRecordingResult Result = Writer->StopAndWait(EStopReason::Requested);
					TestEqual(TEXT("direct writer finalized"), Result.State, ERecordingState::Finalized);
					TestTrue(TEXT("index overflow reported"), Result.Warnings.ContainsByPredicate([](const FString& Warning)
					{
						return Warning.Contains(TEXT("MaxFrameRecords"));
					}));
					TestTrue(TEXT("no incomplete frame index"), Writer->GetFrameRecords().IsEmpty());
					TestTrue(TEXT("duration without index"), Result.DurationSeconds > 0.0);
					Recorder->DiscardRecording(Handle);
					TestTrue(TEXT("replacement survives"), IFileManager::Get().FileSize(*Path) > 0);
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		It(TEXT("reserves partial and final output names until finish"), [this]()
		{
			using namespace UE::RealtimeRecorder;
			const FString Dir = Recorder->GetFileDirectory() / TestDirectory;
			const FString Path = Dir / TEXT("output.mp4");
			const FVideoStreamInfo VideoInfo{};
			FString Error;
			auto First = MakeMp4Sink(Path);
			TestTrue(TEXT("reserve MP4"), First->Begin(VideoInfo, Error));
			TestFalse(TEXT("duplicate separator"), MakeMp4Sink(Dir + TEXT("//output.mp4"))->Begin(VideoInfo, Error));
			FMp4SinkOptions Direct;
			Direct.bWritePartialFile = false;
			TestFalse(TEXT("partial name reserved"), MakeMp4Sink(Path + TEXT(".partial"), Direct)->Begin(VideoInfo, Error));
			FMp4RecoveryResult Recovery;
			TestFalse(TEXT("cannot recover active recording"), RecoverPartialMp4(Path + TEXT(".partial"), Recovery, Error));
			TestTrue(TEXT("rejected before opening"), Error.Contains(TEXT("already active")));
			TestTrue(TEXT("discard MP4"), First->Finish(false, Error));
			auto Next = MakeMp4Sink(Path);
			TestTrue(TEXT("reservation released"), Next->Begin(VideoInfo, Error));
			Next->Finish(false, Error);
		});

		It(TEXT("fits even sizes without floating point truncation"), [this]()
		{
			using UE::RealtimeRecorder::FitEncodeSize;
			TestEqual(TEXT("exact long edge"), FitEncodeSize(FIntPoint(47, 32), 6), FIntPoint(6, 4));
			TestEqual(TEXT("scaled edge below two pixels rejected"), FitEncodeSize(FIntPoint(4, 1024), 16), FIntPoint::ZeroValue);
			TestEqual(TEXT("one pixel source rejected"), FitEncodeSize(FIntPoint(1, 1024), 512), FIntPoint::ZeroValue);
		});

		It(TEXT("preserves an existing partial on sink rejection and a direct file on producer failure"), [this]()
		{
			class FFailingProducer final : public UE::RealtimeRecorder::IVideoProducer
			{
			public:
				virtual bool Start(const TSharedRef<UE::RealtimeRecorder::IVideoFrameReceiver, ESPMode::ThreadSafe>&, FString& OutError) override
				{
					OutError = TEXT("forced startup failure");
					return false;
				}
				virtual void Stop() override {}
				virtual FIntPoint GetSourceSize() const override { return FIntPoint(320, 240); }
				virtual bool IsSourceAlive() const override { return true; }
				virtual FString GetDescription() const override { return TEXT("failing producer"); }
			};

			const FString Dir = FPaths::Combine(Recorder->GetFileDirectory(), TestDirectory);
			IFileManager::Get().MakeDirectory(*Dir, true);
			const FString Sentinel = TEXT("existing-content");

			for (const bool bPartial : { true, false })
			{
				const FString BasePath = FPaths::Combine(Dir, bPartial ? TEXT("preserve_partial.mp4") : TEXT("preserve_direct.mp4"));
				const FString ExistingPath = bPartial ? BasePath + TEXT(".partial") : BasePath;
				TestTrue(TEXT("wrote sentinel file"), FFileHelper::SaveStringToFile(Sentinel, *ExistingPath));

				UE::RealtimeRecorder::FMp4SinkOptions SinkOptions;
				SinkOptions.bWritePartialFile = bPartial;
				UE::RealtimeRecorder::FRecordingSettings Settings;
				Settings.FrameRate = 30;
				Settings.VideoCodec = UE::RealtimeRecorder::HasHardwareH264Encoder() ? UE::RealtimeRecorder::EVideoCodec::H264 : UE::RealtimeRecorder::EVideoCodec::VP9;
				FString Error;
				const TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe> Sink = UE::RealtimeRecorder::MakeMp4Sink(BasePath, SinkOptions);
				TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording = UE::RealtimeRecorder::FRealtimeRecording::Create(
					MakeShared<FFailingProducer, ESPMode::ThreadSafe>(),
					{ Sink },
					Settings,
					Error);
				TestFalse(TEXT("creation failed"), Recording.IsValid());
				TestTrue(TEXT("failure came from the expected stage"), Error.Contains(bPartial ? TEXT("partial recording already exists") : TEXT("forced startup failure")));
				TestTrue(TEXT("pre-existing file still exists"), IFileManager::Get().FileExists(*ExistingPath));
				FString Contents;
				TestTrue(TEXT("pre-existing file readable"), FFileHelper::LoadFileToString(Contents, *ExistingPath));
				TestEqual(TEXT("pre-existing file intact"), Contents, Sentinel);
				IFileManager::Get().Delete(*ExistingPath, false, true, true);
				TestTrue(TEXT("failed startup released the path"), UE::RealtimeRecorder::MakeMp4Sink(BasePath)->Begin({}, Error));
			}
		});

		LatentIt(TEXT("preserves FramesAccepted in GetProgress after completion"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			UTextureRenderTarget2D* const LocalRenderTarget = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
			LocalRenderTarget->InitCustomFormat(320, 240, PF_B8G8R8A8, false);
			LocalRenderTarget->UpdateResourceImmediate(true);
			TStrongObjectPtr<UTextureRenderTarget2D> Guard(LocalRenderTarget);

			FRealtimeRecordingRequest Request = MakeRequest(TEXT("progress_accepted.mp4"));
			Request.Codec = ERealtimeRecordingCodec::VP9;
			Request.Source = ERealtimeRecordingSource::RenderTarget;
			Request.SourceTexture = LocalRenderTarget;
			Request.FrameRate = 10;
			Request.MaxDurationSeconds = 0.0;
			const FRealtimeRecordingHandle RecHandle = Recorder->StartRecording(Request);
			if (!TestTrue(TEXT("recording started"), RecHandle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const double Start = FPlatformTime::Seconds();
			WaitUntil([this, RecHandle, Start]()
			{
				return Recorder->GetProgress(RecHandle).FramesAccepted >= 3 || FPlatformTime::Seconds() - Start > 3.0;
			}, 5.0, [this, RecHandle, Guard, Done](bool)
			{
				const FRealtimeRecordingProgress Before = Recorder->GetProgress(RecHandle);
				TestTrue(TEXT("FramesAccepted > 0 while running"), Before.FramesAccepted > 0);
				PendingResult = TStrongObjectPtr<UAsyncResultRealtimeRecording>(Recorder->StopRecording(RecHandle));
				WaitUntil([this]() { return PendingResult->bIsComplete; }, RecordingTimeoutSeconds, [this, RecHandle, Before, Guard](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					const FRealtimeRecordingProgress After = Recorder->GetProgress(RecHandle);
					TestEqual(TEXT("terminal state is Finalized"), After.State, ERealtimeRecordingState::Finalized);
					TestTrue(TEXT("FramesAccepted preserved after completion"), After.FramesAccepted >= Before.FramesAccepted);
					TestTrue(TEXT("FramesAccepted > 0 after completion"), After.FramesAccepted > 0);
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});

		LatentIt(TEXT("completes multiple waiters on the same recording cleanly"), FTimespan::FromSeconds(LatentTimeoutSeconds), [this](const FDoneDelegate& Done)
		{
			UTextureRenderTarget2D* const LocalRenderTarget = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
			LocalRenderTarget->InitCustomFormat(320, 240, PF_B8G8R8A8, false);
			LocalRenderTarget->UpdateResourceImmediate(true);
			TStrongObjectPtr<UTextureRenderTarget2D> Guard(LocalRenderTarget);

			FRealtimeRecordingRequest Request = MakeRequest(TEXT("multi_waiter.mp4"));
			Request.Source = ERealtimeRecordingSource::RenderTarget;
			Request.SourceTexture = LocalRenderTarget;
			Request.FrameRate = 10;
			const FRealtimeRecordingHandle RecHandle = Recorder->StartRecording(Request);
			if (!TestTrue(TEXT("recording started"), RecHandle.Id.IsValid()))
			{
				Done.Execute();
				return;
			}
			const double Start = FPlatformTime::Seconds();
			WaitUntil([Start]() { return FPlatformTime::Seconds() - Start > 0.5; }, 5.0, [this, RecHandle, Guard, Done](bool)
			{
				TStrongObjectPtr<UAsyncResultRealtimeRecording> FirstWaiter(Recorder->StopRecording(RecHandle));
				TStrongObjectPtr<UAsyncResultRealtimeRecording> SecondWaiter(Recorder->StopRecording(RecHandle));
				WaitUntil([FirstWaiter, SecondWaiter]() { return FirstWaiter->bIsComplete && SecondWaiter->bIsComplete; }, RecordingTimeoutSeconds,
					[this, RecHandle, FirstWaiter, SecondWaiter, Guard](bool bTimedOut)
				{
					TestFalse(TEXT("timed out"), bTimedOut);
					TestEqual(TEXT("first waiter handle matches"), FirstWaiter->Value.Handle.Id, RecHandle.Id);
					TestEqual(TEXT("second waiter handle matches"), SecondWaiter->Value.Handle.Id, RecHandle.Id);
					TestEqual(TEXT("first waiter state matches"), FirstWaiter->Value.State, ERealtimeRecordingState::Finalized);
					TestEqual(TEXT("second waiter state matches"), SecondWaiter->Value.State, ERealtimeRecordingState::Finalized);
				}, Done);
			}, FDoneDelegate::CreateLambda([]() {}));
		});
	});
}

#endif
