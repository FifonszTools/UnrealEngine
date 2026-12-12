// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/IntPoint.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Recording/RecordingRetention.h"

#if WITH_SCENECAPTURE_REALTIME_RECORDER
#include "RealtimeRecorderTypes.h"
#include "Recording/RecordingFrameSource.h"
#include "Recording/SceneCaptureRecorder.h"
#include "RecorderVideoProducer.h"
#include "RecorderViewportIds.h"
#include "RenderingThread.h"
#include "SceneCaptureRecordingTestListener.h"
#include "SceneCaptureRecordingTypes.h"
#include "Templates/ValueOrError.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SWidget.h"

#if WITH_EDITOR
#include "Editor.h"
#endif
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

// The recording specs need the Realtime Recorder; retention below does not.
#if WITH_SCENECAPTURE_REALTIME_RECORDER

namespace
{
	namespace SceneCaptureRecording = UE::SceneCaptureToolset::Recording;

	/** A producer that never delivers a frame, for a viewport that presents nothing. */
	class FSilentProducer final : public UE::RealtimeRecorder::IVideoProducer
	{
	public:
		explicit FSilentProducer(FIntPoint InSize)
			: Size(InSize)
		{
		}

		virtual bool Start(const TSharedRef<UE::RealtimeRecorder::IVideoFrameReceiver, ESPMode::ThreadSafe>&, FString&) override
		{
			return true;
		}

		virtual void Stop() override
		{
		}

		virtual FIntPoint GetSourceSize() const override
		{
			return Size;
		}

		virtual bool IsSourceAlive() const override
		{
			return true;
		}

		virtual FString GetDescription() const override
		{
			return TEXT("a silent producer");
		}

	private:
		FIntPoint Size;
	};

	/** A stand-in viewport: a render target the recorder reads every engine tick, plus the toolset-facing state. */
	class FFakeSource final : public SceneCaptureRecording::IRecordingFrameSource
	{
	public:
		// Above every hardware encoder's minimum frame size.
		FIntPoint Size = FIntPoint(320, 180);
		bool bAlive = true;
		bool bStopped = false;
		int32 Ticks = 0;
		TArray<FString> PendingWarnings;
		TArray<TSharedRef<SWidget>> Overlays;
		FString Name = TEXT("Fake viewport");
		TSharedPtr<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> Producer;

		virtual FIntPoint GetOutputSize() const override
		{
			return Size;
		}

		virtual bool IsAlive() const override
		{
			return bAlive;
		}

		virtual TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> GetProducer() override
		{
			return Producer.ToSharedRef();
		}

		virtual void Tick() override
		{
			++Ticks;
		}

		virtual void CollectWarnings(TArray<FString>& Out) override
		{
			Out.Append(MoveTemp(PendingWarnings));
			PendingWarnings.Reset();
		}

		virtual void Stop() override
		{
			bStopped = true;
		}

		virtual void AttachOverlay(const TSharedRef<SWidget>& W) override
		{
			Overlays.Add(W);
		}

		virtual void DetachOverlay(const TSharedRef<SWidget>& W) override
		{
			Overlays.Remove(W);
		}

		virtual TOptional<FVector2D> GetViewportTopRightOnScreen() const override
		{
			return {};
		}

		virtual FString GetViewportName() const override
		{
			return Name;
		}
	};

	/** What the recorder owns and destroys when a recording settles; forwards to a test-owned FFakeSource. */
	class FFakeSourceProxy final : public SceneCaptureRecording::IRecordingFrameSource
	{
	public:
		explicit FFakeSourceProxy(TSharedRef<FFakeSource> InSource)
			: Source(MoveTemp(InSource))
		{
		}

		virtual FIntPoint GetOutputSize() const override
		{
			return Source->GetOutputSize();
		}

		virtual bool IsAlive() const override
		{
			return Source->IsAlive();
		}

		virtual TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> GetProducer() override
		{
			return Source->GetProducer();
		}

		virtual void Tick() override
		{
			Source->Tick();
		}

		virtual void CollectWarnings(TArray<FString>& Out) override
		{
			Source->CollectWarnings(Out);
		}

		virtual void Stop() override
		{
			Source->Stop();
		}

		virtual void AttachOverlay(const TSharedRef<SWidget>& W) override
		{
			Source->AttachOverlay(W);
		}

		virtual void DetachOverlay(const TSharedRef<SWidget>& W) override
		{
			Source->DetachOverlay(W);
		}

		virtual TOptional<FVector2D> GetViewportTopRightOnScreen() const override
		{
			return Source->GetViewportTopRightOnScreen();
		}

		virtual FString GetViewportName() const override
		{
			return Source->GetViewportName();
		}

	private:
		TSharedRef<FFakeSource> Source;
	};

	using FRecordingResultPtr = TStrongObjectPtr<UToolCallAsyncResultSceneCaptureRecording>;

	FRecordingResultPtr MakeRecordingResult()
	{
		return FRecordingResultPtr(NewObject<UToolCallAsyncResultSceneCaptureRecording>());
	}

	TStrongObjectPtr<USceneCaptureRecordingTestListener> ListenTo(UToolCallAsyncResultSceneCaptureRecording* Result)
	{
		TStrongObjectPtr<USceneCaptureRecordingTestListener> Listener(NewObject<USceneCaptureRecordingTestListener>());
		Result->OnCompleted.AddDynamic(Listener.Get(), &USceneCaptureRecordingTestListener::OnResultCompleted);
		return Listener;
	}

	FString JoinWarnings(const TArray<FString>& Warnings)
	{
		return FString::Join(Warnings, TEXT(" | "));
	}

	constexpr double RecordingTimeoutSeconds = 30.0;

	/** Polls Condition every tick until it holds or TimeoutSeconds pass, then runs Then and completes the latent step. */
	void WaitUntil(TFunction<bool()> Condition, double TimeoutSeconds, TFunction<void(bool bTimedOut)> Then, const FDoneDelegate& Done)
	{
		const double Start = FPlatformTime::Seconds();
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Condition = MoveTemp(Condition), Then = MoveTemp(Then), Done, Start, TimeoutSeconds](float)
		{
			const bool bTimedOut = FPlatformTime::Seconds() - Start > TimeoutSeconds;
			if (!Condition() && !bTimedOut)
			{
				return true;
			}
			Then(bTimedOut);
			Done.Execute();
			return false;
		}));
	}

	/** Runs Then once Seconds of wall time have passed, without completing a latent step. */
	void After(double Seconds, TFunction<void()> Then)
	{
		const double Start = FPlatformTime::Seconds();
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Then = MoveTemp(Then), Start, Seconds](float)
		{
			if (FPlatformTime::Seconds() - Start < Seconds)
			{
				return true;
			}
			Then();
			return false;
		}));
	}
}

BEGIN_DEFINE_SPEC(FSceneCaptureRecordingSpec, "AIAssistant.Toolsets.SceneCaptureToolset.Recording",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)
	TOptional<uint64> FakeFreeBytes;
	TOptional<FSceneCaptureWorldInfo> FakeWorldInfo;
	TSharedPtr<FFakeSource> Source;
	TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;
	FString Directory;
	int32 SourcesCreated = 0;
	bool bSilentSource = false;

	SceneCaptureRecording::FSceneCaptureRecorder& Recorder()
	{
		return SceneCaptureRecording::FSceneCaptureRecorder::Get();
	}

	void InstallHooks()
	{
		SceneCaptureRecording::FRecorderHooks Hooks;
		Hooks.FreeDiskBytes = [this](const FString&) -> TOptional<uint64>
		{
			return FakeFreeBytes;
		};
		Hooks.CreateSource = [this](const FSceneCaptureRecordingOptions&, FIntPoint& OutSize, FString&) -> TUniquePtr<SceneCaptureRecording::IRecordingFrameSource>
		{
			++SourcesCreated;
			Source = MakeShared<FFakeSource>();
			Source->Producer = bSilentSource
				? StaticCastSharedRef<UE::RealtimeRecorder::IVideoProducer>(MakeShared<FSilentProducer, ESPMode::ThreadSafe>(Source->Size))
				: UE::RealtimeRecorder::MakeRenderTargetProducer(*RenderTarget);
			OutSize = Source->Size;
			return MakeUnique<FFakeSourceProxy>(Source.ToSharedRef());
		};
		Hooks.FindWorldInfo = [this](const UWorld*)
		{
			return FakeWorldInfo;
		};
		Hooks.RecordingsDirectory = Directory;
		Hooks.bShowIndicator = false;
		Recorder().SetHooksForTesting(Hooks);
	}

	FSceneCaptureRecordingOptions MakeOptions(float MaxDurationSeconds = 30.f)
	{
		FSceneCaptureRecordingOptions Options;
		Options.Source = ESceneCaptureRecordingSource::GameViewport;
		Options.MaxDurationSeconds = MaxDurationSeconds;
		return Options;
	}

	FGuid StartRecording(const FSceneCaptureRecordingOptions& Options)
	{
		FSceneCaptureRecordingStatus Status;
		FString Error;
		TestTrue(FString::Printf(TEXT("Start succeeds (error: '%s')"), *Error), Recorder().Start(Options, {}, Status, Error));
		return Status.RecordingId;
	}

	TOptional<FSceneCaptureRecordingStatus> FindListed(const TArray<FSceneCaptureRecordingStatus>& Statuses, const FGuid& Id)
	{
		if (const FSceneCaptureRecordingStatus* Found = Statuses.FindByPredicate([&Id](const FSceneCaptureRecordingStatus& Status)
		{
			return Status.RecordingId == Id;
		}))
		{
			return *Found;
		}
		return {};
	}

	TOptional<int32> SavedSharedContextCVar;

	void SetSharedContextCVar(int32 Value)
	{
		if (IConsoleVariable* const Var = IConsoleManager::Get().FindConsoleVariable(TEXT("RealtimeRecorder.Debug.TreatRHIAsSharedContext")))
		{
			if (!SavedSharedContextCVar.IsSet())
			{
				SavedSharedContextCVar = Var->GetInt();
			}
			Var->Set(Value, ECVF_SetByCode);
		}
	}

	void RestoreSharedContextCVar()
	{
		if (SavedSharedContextCVar.IsSet())
		{
			if (IConsoleVariable* const Var = IConsoleManager::Get().FindConsoleVariable(TEXT("RealtimeRecorder.Debug.TreatRHIAsSharedContext")))
			{
				Var->Set(SavedSharedContextCVar.GetValue(), ECVF_SetByCode);
			}
			SavedSharedContextCVar.Reset();
		}
	}

	TArray<FString> FindRecordingFiles(const FString& Pattern) const
	{
		TArray<FString> Files;
		IFileManager::Get().FindFiles(Files, *FPaths::Combine(Directory, Pattern), true, false);
		return Files;
	}

END_DEFINE_SPEC(FSceneCaptureRecordingSpec)

void FSceneCaptureRecordingSpec::Define()
{
	BeforeEach([this]()
	{
		Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation"), TEXT("SceneCaptureRecordingSpec"), FGuid::NewGuid().ToString()));
		IFileManager::Get().MakeDirectory(*Directory, true);
		RenderTarget = TStrongObjectPtr<UTextureRenderTarget2D>(NewObject<UTextureRenderTarget2D>(GetTransientPackage()));
		RenderTarget->RenderTargetFormat = RTF_RGBA8;
		RenderTarget->ClearColor = FLinearColor::Red;
		RenderTarget->InitAutoFormat(320, 180);
		RenderTarget->UpdateResourceImmediate(true);
		FakeFreeBytes.Reset();
		FakeWorldInfo.Reset();
		SourcesCreated = 0;
		bSilentSource = false;
		Recorder().ResetForTesting();
		InstallHooks();
	});

	AfterEach([this]()
	{
		RestoreSharedContextCVar();
		Recorder().ResetForTesting();
		Recorder().SetHooksForTesting({});
		Source.Reset();
		RenderTarget.Reset();
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	});

	It("StartReturnsStatusAndListShowsActive", [this]()
	{
		const FGuid Id = StartRecording(MakeOptions());
		TestTrue(TEXT("Id is set"), Id.IsValid());
		const TOptional<FSceneCaptureRecordingStatus> Status = FindListed(Recorder().List(), Id);
		if (TestTrue(TEXT("Listed"), Status.IsSet()))
		{
			TestTrue(TEXT("Active"), Status->bActive);
			TestFalse(TEXT("Not finalizing"), Status->bFinalizing);
			TestEqual(TEXT("Width"), Status->Width, 320);
			TestEqual(TEXT("Height"), Status->Height, 180);
			TestEqual(TEXT("ViewportName"), Status->ViewportName, FString(TEXT("Fake viewport")));
		}
	});

	It("SeveralRecordingsRunAtOnce", [this]()
	{
		const FGuid First = StartRecording(MakeOptions());
		const FGuid Second = StartRecording(MakeOptions());
		TestTrue(TEXT("Both started with different ids"), First.IsValid() && Second.IsValid() && First != Second);
		const TArray<FSceneCaptureRecordingStatus> Listed = Recorder().List();
		const TOptional<FSceneCaptureRecordingStatus> FirstStatus = FindListed(Listed, First);
		const TOptional<FSceneCaptureRecordingStatus> SecondStatus = FindListed(Listed, Second);
		TestTrue(TEXT("Both are active"), FirstStatus.IsSet() && SecondStatus.IsSet() && FirstStatus->bActive && SecondStatus->bActive);
		TestEqual(TEXT("Each has its own frame source"), Recorder().GetActiveSourcesForTesting().Num(), 2);
	});

	LatentIt("FallsBackToVP9WithoutAHardwareSession", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		// One hardware session at a time, as where sessions share a context (Linux/Vulkan): the second recording finds none
		// and must still record, on the CPU, where the toolset's ffmpeg H.264 backend used to take over.
		SetSharedContextCVar(1);
		StartRecording(MakeOptions());
		const FRecordingResultPtr Result = MakeRecordingResult();
		Recorder().Record(MakeOptions(), 1.0f, Result.Get());
		WaitUntil([Result]() { return Result->bIsComplete; }, RecordingTimeoutSeconds, [this, Result](bool bTimedOut)
		{
			RestoreSharedContextCVar();
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(FString::Printf(TEXT("No error ('%s')"), *Result->Error), Result->Error.IsEmpty());
			TestTrue(FString::Printf(TEXT("%d frames"), Result->Value.FrameCount), Result->Value.FrameCount > 0);
			TestTrue(TEXT("The file exists"), IFileManager::Get().FileExists(*Result->Value.FilesystemPath));
			TestTrue(FString::Printf(TEXT("A warning names the VP9 fallback (%s)"), *FString::Join(Result->Value.Warnings, TEXT(" | "))),
				Result->Value.Warnings.ContainsByPredicate([](const FString& Warning) { return Warning.Contains(TEXT("VP9")); }));
			// The file itself is VP9: its sample description is a 'vp09' entry ('avc1' also appears as an ftyp brand).
			TArray<uint8> Bytes;
			FFileHelper::LoadFileToArray(Bytes, *Result->Value.FilesystemPath);
			const auto HasFourCC = [&Bytes](const char* FourCC)
			{
				for (int32 Index = 0; Index + 4 <= Bytes.Num(); ++Index)
				{
					if (FMemory::Memcmp(Bytes.GetData() + Index, FourCC, 4) == 0)
					{
						return true;
					}
				}
				return false;
			};
			TestTrue(TEXT("The file's video sample entry is vp09"), HasFourCC("vp09"));
		}, Done);
	});

	LatentIt("DurationLimitFinalizesAndLaterStopReturnsStored", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FGuid Id = StartRecording(MakeOptions(1.0f));
		WaitUntil([this]() { return Recorder().List().ContainsByPredicate([](const FSceneCaptureRecordingStatus& Status) { return Status.Result.IsSet(); }); }, RecordingTimeoutSeconds,
			[this, Id](bool bTimedOut)
			{
				TestFalse(TEXT("Timed out"), bTimedOut);
				const FRecordingResultPtr First = MakeRecordingResult();
				Recorder().Stop(Id, First.Get());
				TestTrue(TEXT("Completes at once"), First->bIsComplete);
				TestTrue(FString::Printf(TEXT("No error ('%s')"), *First->Error), First->Error.IsEmpty());
				TestTrue(TEXT("StopReason is DurationLimit"), First->Value.StopReason == ESceneCaptureRecordingStopReason::DurationLimit);
				TestTrue(TEXT("The file exists"), IFileManager::Get().FileExists(*First->Value.FilesystemPath));
				TestFalse(TEXT("No .partial is left"), IFileManager::Get().FileExists(*(First->Value.FilesystemPath + TEXT(".partial"))));
				TestTrue(FString::Printf(TEXT("Path '%s' is /Saved/.../Viewport_*"), *First->Value.FilePath), First->Value.FilePath.StartsWith(TEXT("/Saved/")) && First->Value.FilePath.Contains(TEXT("/Viewport_")));
				TestTrue(FString::Printf(TEXT("%d frames"), First->Value.FrameCount), First->Value.FrameCount > 0);
				TestTrue(FString::Printf(TEXT("Duration %.2f s"), First->Value.DurationSeconds), First->Value.DurationSeconds > 0.5 && First->Value.DurationSeconds < 2.0);
				TestTrue(TEXT("The source was stopped"), Source->bStopped);
				const FRecordingResultPtr Second = MakeRecordingResult();
				Recorder().Stop(Id, Second.Get());
				TestEqual(TEXT("A second Stop returns the stored file"), Second->Value.FilesystemPath, First->Value.FilesystemPath);
			}, Done);
	});

	LatentIt("RecordViewportUsesRequestedReason", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FRecordingResultPtr Result = MakeRecordingResult();
		Recorder().Record(MakeOptions(), 1.0f, Result.Get());
		WaitUntil([Result]() { return Result->bIsComplete; }, RecordingTimeoutSeconds, [this, Result](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(FString::Printf(TEXT("No error ('%s')"), *Result->Error), Result->Error.IsEmpty());
			TestTrue(TEXT("StopReason is Requested"), Result->Value.StopReason == ESceneCaptureRecordingStopReason::Requested);
		}, Done);
	});

	LatentIt("ViewportClosedFinalizes", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FGuid Id = StartRecording(MakeOptions());
		const FRecordingResultPtr Result = MakeRecordingResult();
		After(0.5, [this]()
		{
			Source->bAlive = false;
		});
		WaitUntil([this, Id]() { const TOptional<FSceneCaptureRecordingStatus> Listed = FindListed(Recorder().List(), Id); return Listed.IsSet() && Listed->Result.IsSet(); }, RecordingTimeoutSeconds,
			[this, Id, Result](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			Recorder().Stop(Id, Result.Get());
			TestTrue(FString::Printf(TEXT("No error ('%s')"), *Result->Error), Result->Error.IsEmpty());
			TestTrue(TEXT("StopReason is ViewportClosed"), Result->Value.StopReason == ESceneCaptureRecordingStopReason::ViewportClosed);
			TestTrue(TEXT("The source was stopped"), Source->bStopped);
		}, Done);
	});

	LatentIt("StopFromUserKeepsTheFile", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FGuid Id = StartRecording(MakeOptions());
		const FRecordingResultPtr Result = MakeRecordingResult();
		After(0.5, [this, Id, Result]()
		{
			Recorder().StopFromUser(Id);
			Recorder().Stop(Id, Result.Get());
		});
		WaitUntil([Result]() { return Result->bIsComplete; }, RecordingTimeoutSeconds, [this, Result](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(TEXT("StopReason is Requested"), Result->Value.StopReason == ESceneCaptureRecordingStopReason::Requested);
			TestTrue(TEXT("The file exists"), IFileManager::Get().FileExists(*Result->Value.FilesystemPath));
		}, Done);
	});

	LatentIt("UserCancelDiscardsAndErrors", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FGuid Id = StartRecording(MakeOptions());
		const FRecordingResultPtr Result = MakeRecordingResult();
		const TStrongObjectPtr<USceneCaptureRecordingTestListener> Listener = ListenTo(Result.Get());
		After(0.5, [this, Id, Result]()
		{
			Recorder().Stop(Id, Result.Get());
			// Cancel on the next tick so finalization is already underway without re-entering FTSTicker::Tick().
			After(0.0, [this, Id]()
			{
				Recorder().CancelFromUser(Id);
			});
		});
		WaitUntil([Result]() { return Result->bIsComplete; }, RecordingTimeoutSeconds, [this, Id, Result, Listener](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(FString::Printf(TEXT("Error '%s' is the cancel text"), *Result->Error), Result->Error.StartsWith(TEXT("The user canceled this recording and it was discarded.")));
			TestEqual(TEXT("Completed once"), Listener->CompletedCount, 1);
			TestEqual(TEXT("No mp4 or partial left"), FindRecordingFiles(TEXT("Viewport_*.mp4*")).Num(), 0);
			const TOptional<FSceneCaptureRecordingStatus> Listed = FindListed(Recorder().List(), Id);
			TestTrue(TEXT("Listed as CanceledByUser without a result"), Listed.IsSet() && Listed->StopReason == ESceneCaptureRecordingStopReason::CanceledByUser && !Listed->Result.IsSet());
		}, Done);
	});

	LatentIt("CancelOnlyTouchesItsOwnRecording", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FGuid Canceled = StartRecording(MakeOptions());
		const FGuid Kept = StartRecording(MakeOptions());
		const FRecordingResultPtr CanceledResult = MakeRecordingResult();
		const FRecordingResultPtr KeptResult = MakeRecordingResult();
		After(0.5, [this, Canceled, Kept, CanceledResult, KeptResult]()
		{
			Recorder().Stop(Canceled, CanceledResult.Get());
			Recorder().CancelFromUser(Canceled);
			Recorder().Stop(Kept, KeptResult.Get());
		});
		WaitUntil([CanceledResult, KeptResult]() { return CanceledResult->bIsComplete && KeptResult->bIsComplete; }, RecordingTimeoutSeconds, [this, CanceledResult, KeptResult](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(TEXT("The canceled one was discarded"), CanceledResult->Error.StartsWith(TEXT("The user canceled this recording")));
			TestTrue(FString::Printf(TEXT("The other was kept (error '%s')"), *KeptResult->Error), KeptResult->Error.IsEmpty() && IFileManager::Get().FileExists(*KeptResult->Value.FilesystemPath));
		}, Done);
	});

	It("EnginePreExitStopsCaptureAndKeepsFile", [this]()
	{
		const FGuid Id = StartRecording(MakeOptions());
		// A few engine ticks' worth of frames, so the file has footage; latent waits are not needed for that.
		const double Until = FPlatformTime::Seconds() + 0.5;
		while (FPlatformTime::Seconds() < Until)
		{
			FlushRenderingCommands();
			FTSTicker::GetCoreTicker().Tick(0.016f);
			FPlatformProcess::Sleep(0.016f);
		}
		Recorder().HandleEnginePreExitForTesting();
		const TOptional<FSceneCaptureRecordingStatus> Listed = FindListed(Recorder().List(), Id);
		if (TestTrue(TEXT("Settled and listed"), Listed.IsSet()))
		{
			TestFalse(TEXT("Not active"), Listed->bActive);
			TestTrue(FString::Printf(TEXT("Kept a file (error '%s')"), *Listed->Error), Listed->Result.IsSet());
			if (Listed->Result.IsSet())
			{
				TestTrue(TEXT("The kept file exists"), IFileManager::Get().FileExists(*Listed->Result->FilesystemPath));
			}
		}
	});

	It("OptsOutOfCPUThrottlingWhileActive", [this]()
	{
		TestFalse(TEXT("Not registered while idle"), Recorder().IsCPUThrottlingOptOutRegisteredForTesting());
		StartRecording(MakeOptions());
#if WITH_EDITOR
		TestEqual(TEXT("Registered while recording"), Recorder().IsCPUThrottlingOptOutRegisteredForTesting(), GEditor != nullptr);
#endif
		Recorder().ResetForTesting();
		TestFalse(TEXT("Removed once settled"), Recorder().IsCPUThrottlingOptOutRegisteredForTesting());
	});

	LatentIt("ZeroFramesIsError", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		bSilentSource = true;
		const FRecordingResultPtr Result = MakeRecordingResult();
		Recorder().Record(MakeOptions(), 0.5f, Result.Get());
		WaitUntil([Result]() { return Result->bIsComplete; }, RecordingTimeoutSeconds, [this, Result](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(FString::Printf(TEXT("Error '%s' says no frames"), *Result->Error), Result->Error.Contains(TEXT("produced no frames")));
			TestEqual(TEXT("No mp4 left"), FindRecordingFiles(TEXT("Viewport_*.mp4")).Num(), 0);
		}, Done);
	});

	It("FileNamesAreUniqueForTheSameTime", [this]()
	{
		const FDateTime Time(2026, 1, 2, 3, 4, 5);
		const FString First = SceneCaptureRecording::MakeRecordingFileName(Time, FGuid::NewGuid());
		const FString Second = SceneCaptureRecording::MakeRecordingFileName(Time, FGuid::NewGuid());
		TestNotEqual(TEXT("Different ids give different names"), First, Second);
		TestTrue(FString::Printf(TEXT("'%s' has the time"), *First), First.StartsWith(TEXT("Viewport_20260102-030405_")) && First.EndsWith(TEXT(".mp4")));
	});

	LatentIt("OwnerSidecarLivesWithThePartial", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		const FGuid Id = StartRecording(MakeOptions());
		TestEqual(TEXT("One sidecar while recording"), FindRecordingFiles(TEXT("*.mp4.partial.owner")).Num(), 1);
		// The sink opens its .partial at the first fragment, so there is at most one this early.
		TestTrue(TEXT("At most one partial while recording"), FindRecordingFiles(TEXT("*.mp4.partial")).Num() <= 1);
		const FRecordingResultPtr Result = MakeRecordingResult();
		After(0.5, [this, Id, Result]()
		{
			Recorder().Stop(Id, Result.Get());
		});
		WaitUntil([Result]() { return Result->bIsComplete; }, RecordingTimeoutSeconds, [this](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestEqual(TEXT("No sidecar after"), FindRecordingFiles(TEXT("*.owner")).Num(), 0);
			TestEqual(TEXT("No partial after"), FindRecordingFiles(TEXT("*.partial")).Num(), 0);
			TestEqual(TEXT("One mp4 after"), FindRecordingFiles(TEXT("*.mp4")).Num(), 1);
		}, Done);
	});

	It("DiskFloorRejectsStart", [this]()
	{
		FakeFreeBytes = static_cast<uint64>(10) * 1024 * 1024;
		FSceneCaptureRecordingStatus Status;
		FString Error;
		TestFalse(TEXT("Start fails"), Recorder().Start(MakeOptions(), {}, Status, Error));
		TestTrue(FString::Printf(TEXT("Error '%s' names the space and the cvar"), *Error), Error.Contains(TEXT("10 MB")) && Error.Contains(TEXT("r.SceneCaptureToolset.RecordingMinFreeDiskMB")));
		TestEqual(TEXT("No source created"), SourcesCreated, 0);
	});

	It("ValidatesOptions", [this]()
	{
		FSceneCaptureRecordingStatus Status;
		FString Error;
		FSceneCaptureRecordingOptions Options = MakeOptions();
		Options.MaxResolution = 0;
		TestFalse(TEXT("MaxResolution 0"), Recorder().Start(Options, {}, Status, Error));
		TestTrue(*Error, Error.Contains(TEXT("MaxResolution")));
		Options = MakeOptions();
		Options.FrameRate = -1.f;
		TestFalse(TEXT("FrameRate -1"), Recorder().Start(Options, {}, Status, Error));
		TestTrue(*Error, Error.Contains(TEXT("FrameRate")));
		Options = MakeOptions(0.f);
		TestFalse(TEXT("MaxDurationSeconds 0"), Recorder().Start(Options, {}, Status, Error));
		TestTrue(*Error, Error.Contains(TEXT("MaxDurationSeconds")));
		TestFalse(TEXT("DurationSeconds 0"), Recorder().Start(MakeOptions(), 0.0, Status, Error));
		TestTrue(*Error, Error.Contains(TEXT("DurationSeconds")));
		Options = MakeOptions();
		Options.Source = ESceneCaptureRecordingSource::EditorViewport;
		Options.CapturePoint = ESceneCaptureRecordingCapturePoint::Rendered;
		TestFalse(TEXT("Rendered capture requires a game viewport"), Recorder().Start(Options, {}, Status, Error));
		TestTrue(*Error, Error.Contains(TEXT("CapturePoint Rendered")));
		TestEqual(TEXT("No source created by rejected options"), SourcesCreated, 0);

		FIntPoint Size;
		FSceneCaptureRecordingOptions RealOptions = MakeOptions();
		RealOptions.World = nullptr;
		TestFalse(TEXT("Null world"), SceneCaptureRecording::CreateViewportFrameSource(RealOptions, Size, Error).IsValid());
		TestTrue(*Error, Error.Contains(TEXT("World is null")));
#if WITH_EDITOR
		RealOptions.World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		if (RealOptions.World)
		{
			TestFalse(TEXT("Editor world"), SceneCaptureRecording::CreateViewportFrameSource(RealOptions, Size, Error).IsValid());
			TestTrue(*Error, Error.Contains(TEXT("PIE or Game")) && Error.Contains(TEXT("Editor")));
		}
#endif
	});

	It("ClampsAndWarns", [this]()
	{
		TArray<FString> Warnings;
		TestEqual(TEXT("Within the limit"), SceneCaptureRecording::ComputeRecordingOutputSize(FIntPoint(1280, 720), 1280, 4096, Warnings), FIntPoint(1280, 720));
		TestEqual(TEXT("Scaled to MaxResolution"), SceneCaptureRecording::ComputeRecordingOutputSize(FIntPoint(1920, 1080), 1280, 4096, Warnings), FIntPoint(1280, 720));
		TestEqual(TEXT("No warning for the caller's own limit"), Warnings.Num(), 0);
		TestEqual(TEXT("Capped by the cvar"), SceneCaptureRecording::ComputeRecordingOutputSize(FIntPoint(1920, 1080), 1920, 960, Warnings), FIntPoint(960, 540));
		TestTrue(TEXT("Cvar warning"), JoinWarnings(Warnings).Contains(TEXT("r.SceneCaptureToolset.MaxResolution")));
		Warnings.Reset();
		TestEqual(TEXT("Odd sizes round down to even"), SceneCaptureRecording::ComputeRecordingOutputSize(FIntPoint(641, 361), 4096, 4096, Warnings), FIntPoint(640, 360));
		TestEqual(TEXT("Fitted inside the encoder limit"), SceneCaptureRecording::ComputeRecordingOutputSize(FIntPoint(8192, 2048), 8192, 8192, Warnings), FIntPoint(4096, 1024));
		TestTrue(TEXT("Encoder warning"), JoinWarnings(Warnings).Contains(TEXT("4096x2304")));
	});

	LatentIt("DurationClampIsReported", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		IConsoleVariable* const MaxSeconds = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SceneCaptureToolset.MaxRecordingSeconds"));
		const float Previous = MaxSeconds ? MaxSeconds->GetFloat() : 600.f;
		if (MaxSeconds)
		{
			MaxSeconds->SetWithCurrentPriority(1.0f);
		}
		const FGuid Id = StartRecording(MakeOptions(600.f));
		if (MaxSeconds)
		{
			MaxSeconds->SetWithCurrentPriority(Previous);
		}
		if (!Id.IsValid() || !Source.IsValid())
		{
			Done.Execute();
			return;
		}
		Source->PendingWarnings.Add(TEXT("A warning from the source."));
		const FRecordingResultPtr Result = MakeRecordingResult();
		WaitUntil([this]() { return Recorder().List().ContainsByPredicate([](const FSceneCaptureRecordingStatus& Status) { return Status.Result.IsSet(); }); }, RecordingTimeoutSeconds,
			[this, Id, Result](bool bTimedOut)
			{
				TestFalse(TEXT("Timed out"), bTimedOut);
				Recorder().Stop(Id, Result.Get());
				const FString Warnings = JoinWarnings(Result->Value.Warnings);
				TestTrue(FString::Printf(TEXT("Warnings '%s' report the clamp"), *Warnings), Warnings.Contains(TEXT("clamped to 1")) && Warnings.Contains(TEXT("r.SceneCaptureToolset.MaxRecordingSeconds")));
				TestTrue(TEXT("Source warnings reach the result"), Warnings.Contains(TEXT("A warning from the source.")));
				TestTrue(TEXT("Stopped at the clamped limit"), Result->Value.StopReason == ESceneCaptureRecordingStopReason::DurationLimit);
			}, Done);
	});

	LatentIt("FrameRateLimitsTheFrames", FTimespan::FromSeconds(RecordingTimeoutSeconds + 5.0), [this](const FDoneDelegate& Done)
	{
		FSceneCaptureRecordingOptions Slow = MakeOptions();
		Slow.FrameRate = 4.f;
		const FRecordingResultPtr SlowResult = MakeRecordingResult();
		Recorder().Record(Slow, 2.0f, SlowResult.Get());
		FSceneCaptureRecordingOptions Every = MakeOptions();
		Every.FrameRate = 0.f;
		const FRecordingResultPtr EveryResult = MakeRecordingResult();
		Recorder().Record(Every, 2.0f, EveryResult.Get());
		WaitUntil([SlowResult, EveryResult]() { return SlowResult->bIsComplete && EveryResult->bIsComplete; }, RecordingTimeoutSeconds, [this, SlowResult, EveryResult](bool bTimedOut)
		{
			TestFalse(TEXT("Timed out"), bTimedOut);
			TestTrue(FString::Printf(TEXT("4 fps for 2 s gives %d frames, about 8"), SlowResult->Value.FrameCount), SlowResult->Value.FrameCount >= 6 && SlowResult->Value.FrameCount <= 10);
			TestTrue(FString::Printf(TEXT("Every frame gives %d frames, more than 4 fps"), EveryResult->Value.FrameCount), EveryResult->Value.FrameCount > SlowResult->Value.FrameCount);
		}, Done);
	});

	It("FrameRateThroughRegistryJson", [this]()
	{
		UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
		if (!TestNotNull(TEXT("Registry"), Registry))
		{
			return;
		}
		// Leaving FrameRate out is the way to ask for the default.
		const TCHAR* const Cases[] = {
			TEXT(R"json({"Options":{"Source":"GameViewport","MaxDurationSeconds":60}})json"),
			TEXT(R"json({"Options":{"Source":"GameViewport","MaxDurationSeconds":60,"FrameRate":0}})json"),
		};
		for (const TCHAR* const Json : Cases)
		{
			const TValueOrError<FString, FString> Started = Registry->ExecuteTool(TEXT("SceneCaptureToolset.SceneCaptureToolset.StartViewportRecording"), Json).Get();
			TestTrue(FString::Printf(TEXT("%s: the call succeeds (error: '%s')"), Json, Started.HasError() ? *Started.GetError() : TEXT("")), Started.HasValue());
			Recorder().ResetForTesting();
		}
	});

	It("UnknownIdErrors", [this]()
	{
		const FRecordingResultPtr Result = MakeRecordingResult();
		const FGuid StaleId = FGuid::NewGuid();
		Recorder().Stop(StaleId, Result.Get());
		TestTrue(TEXT("Completes at once"), Result->bIsComplete);
		TestTrue(FString::Printf(TEXT("Error '%s' names the id and ListViewportRecordings"), *Result->Error),
			Result->Error.Contains(StaleId.ToString(EGuidFormats::DigitsWithHyphens)) && Result->Error.Contains(TEXT("ListViewportRecordings")));
	});
}

BEGIN_DEFINE_SPEC(FSceneCaptureEditorViewportIdsSpec, "AIAssistant.Toolsets.SceneCaptureToolset.EditorViewportIds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FSceneCaptureEditorViewportIdsSpec)

void FSceneCaptureEditorViewportIdsSpec::Define()
{
	// Shared ints stand in for viewport widgets: the map only holds and compares weak pointers.
	It("ReusesIdForSameWidget", [this]()
	{
		UE::RealtimeRecorder::TRecorderViewportIds<int32> Ids;
		const TSharedRef<int32> First = MakeShared<int32>(1);
		const TSharedRef<int32> Second = MakeShared<int32>(2);
		const FGuid FirstId = Ids.FindOrAdd(First);
		const FGuid SecondId = Ids.FindOrAdd(Second);
		TestTrue(TEXT("Ids are set"), FirstId.IsValid() && SecondId.IsValid());
		TestNotEqual(TEXT("Two widgets get different ids"), FirstId, SecondId);
		TestEqual(TEXT("The same widget keeps its id"), Ids.FindOrAdd(First), FirstId);
		TestEqual(TEXT("No duplicate entry"), Ids.Num(), 2);
		TestTrue(TEXT("Find returns the widget"), Ids.Find(SecondId).Get() == &Second.Get());
	});

	It("PrunesDeadEntry", [this]()
	{
		UE::RealtimeRecorder::TRecorderViewportIds<int32> Ids;
		TSharedPtr<int32> Closed = MakeShared<int32>(1);
		const FGuid ClosedId = Ids.FindOrAdd(Closed.ToSharedRef());
		Closed.Reset();
		TestFalse(TEXT("A closed widget's id finds nothing"), Ids.Find(ClosedId).IsValid());
		TestEqual(TEXT("The dead entry is pruned"), Ids.Num(), 0);
		const TSharedRef<int32> Opened = MakeShared<int32>(2);
		const FGuid OpenedId = Ids.FindOrAdd(Opened);
		TestNotEqual(TEXT("A new widget never takes a closed widget's id"), OpenedId, ClosedId);
	});

	It("ReportsUnknownIdAsMissing", [this]()
	{
		UE::RealtimeRecorder::TRecorderViewportIds<int32> Ids;
		const TSharedRef<int32> Widget = MakeShared<int32>(1);
		Ids.FindOrAdd(Widget);
		TestFalse(TEXT("An id never assigned finds nothing"), Ids.Find(FGuid::NewGuid()).IsValid());
		TestFalse(TEXT("An unset id finds nothing"), Ids.Find(FGuid()).IsValid());
	});
}

#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

BEGIN_DEFINE_SPEC(FSceneCaptureRecordingRetentionSpec, "AIAssistant.Toolsets.SceneCaptureToolset.RecordingRetention",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
	FString Directory;

	/** Writes Bytes bytes to Name, stamped HoursAfterBase after a fixed base time; returns the full path. */
	FString MakeFile(const FString& Name, int32 Bytes, int32 HoursAfterBase)
	{
		const FString Path = FPaths::Combine(Directory, Name);
		TArray<uint8> Data;
		Data.SetNumZeroed(Bytes);
		TestTrue(FString::Printf(TEXT("Wrote %s"), *Name), FFileHelper::SaveArrayToFile(Data, *Path));
		TestTrue(FString::Printf(TEXT("Stamped %s"), *Name), IFileManager::Get().SetTimeStamp(*Path, FDateTime(2026, 1, 1) + FTimespan::FromHours(HoursAfterBase)));
		return Path;
	}

	bool Exists(const FString& Path) const
	{
		return IFileManager::Get().FileExists(*Path);
	}
END_DEFINE_SPEC(FSceneCaptureRecordingRetentionSpec)

void FSceneCaptureRecordingRetentionSpec::Define()
{
	BeforeEach([this]()
	{
		Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp"), TEXT("SceneCaptureRetentionTests"),
			FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		IFileManager::Get().MakeDirectory(*Directory, true);
	});

	AfterEach([this]()
	{
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	});

	It("DeletesOldestUntilUnderBudget", [this]()
	{
		const FString A = MakeFile(TEXT("Viewport_A.mp4"), 100, 0);
		const FString B = MakeFile(TEXT("Viewport_B.mp4"), 100, 1);
		const FString C = MakeFile(TEXT("Viewport_C.mp4"), 100, 2);
		const UE::SceneCaptureToolset::Recording::FRetentionOutcome Outcome = UE::SceneCaptureToolset::Recording::PruneRecordings(Directory, 250, C);
		TestFalse(TEXT("A deleted"), Exists(A));
		TestTrue(TEXT("B kept"), Exists(B));
		TestTrue(TEXT("C kept"), Exists(C));
		TestEqual(TEXT("One deletion reported"), Outcome.DeletedFiles.Num(), 1);
		TestEqual(TEXT("TotalBytesAfter"), Outcome.TotalBytesAfter, static_cast<int64>(200));
		TestFalse(TEXT("Kept file is within budget"), Outcome.bKeptFileExceedsBudget);
	});

	It("KeepsOversizedNewest", [this]()
	{
		const FString Older1 = MakeFile(TEXT("Viewport_1.mp4"), 100, 0);
		const FString Older2 = MakeFile(TEXT("Viewport_2.mp4"), 100, 1);
		const FString Kept = MakeFile(TEXT("Viewport_3.mp4"), 500, 2);
		const UE::SceneCaptureToolset::Recording::FRetentionOutcome Outcome = UE::SceneCaptureToolset::Recording::PruneRecordings(Directory, 300, Kept);
		TestFalse(TEXT("Older 1 deleted"), Exists(Older1));
		TestFalse(TEXT("Older 2 deleted"), Exists(Older2));
		TestTrue(TEXT("Kept file remains"), Exists(Kept));
		TestTrue(FString::Printf(TEXT("Deleted oldest first: %s"), *FString::Join(Outcome.DeletedFiles, TEXT(", "))), Outcome.DeletedFiles == TArray<FString>{ Older1, Older2 });
		TestTrue(TEXT("bKeptFileExceedsBudget"), Outcome.bKeptFileExceedsBudget);
	});

	It("IgnoresForeignAndPartial", [this]()
	{
		const FString Notes = MakeFile(TEXT("notes.mp4"), 100, 0);
		const FString Partial = MakeFile(TEXT("Viewport_X.mp4.partial"), 100, 1);
		const FString Text = MakeFile(TEXT("Viewport_Y.txt"), 100, 2);
		const UE::SceneCaptureToolset::Recording::FRetentionOutcome Outcome = UE::SceneCaptureToolset::Recording::PruneRecordings(Directory, 0, FString());
		TestTrue(TEXT("notes.mp4 survives"), Exists(Notes));
		TestTrue(TEXT("Viewport_X.mp4.partial survives"), Exists(Partial));
		TestTrue(TEXT("Viewport_Y.txt survives"), Exists(Text));
		TestEqual(TEXT("Nothing deleted"), Outcome.DeletedFiles.Num(), 0);
		TestEqual(TEXT("None of them counts"), Outcome.TotalBytesAfter, static_cast<int64>(0));
	});

	It("SweepDeletesOnlyStaleViewportPartials", [this]()
	{
		const FString A = MakeFile(TEXT("Viewport_A.mp4.partial"), 100, 0);
		const FString B = MakeFile(TEXT("Viewport_B.mp4.partial"), 100, 1);
		const FString C = MakeFile(TEXT("Viewport_C.mp4"), 100, 2);
		const FString Notes = MakeFile(TEXT("notes.mp4.partial"), 100, 3);
		const FString Other = MakeFile(TEXT("Other.txt"), 100, 4);
		TArray<FString> Deleted = UE::SceneCaptureToolset::Recording::SweepStalePartialRecordings(Directory);
		Deleted.Sort();
		TestFalse(TEXT("Viewport_A.mp4.partial deleted"), Exists(A));
		TestFalse(TEXT("Viewport_B.mp4.partial deleted"), Exists(B));
		TestTrue(TEXT("Viewport_C.mp4 survives"), Exists(C));
		TestTrue(TEXT("notes.mp4.partial survives"), Exists(Notes));
		TestTrue(TEXT("Other.txt survives"), Exists(Other));
		TestTrue(FString::Printf(TEXT("Returned exactly A and B: %s"), *FString::Join(Deleted, TEXT(", "))), Deleted == TArray<FString>{ A, B });
	});

	It("SweepKeepsRecentAndOpenPartials", [this]()
	{
		// The video writer opens with delete sharing, so recency is what protects a live recording in another
		// editor; a just-written file stands in for it.
		const FString Recent = FPaths::Combine(Directory, TEXT("Viewport_Recent.mp4.partial"));
		TestTrue(TEXT("Wrote Viewport_Recent.mp4.partial"), FFileHelper::SaveStringToFile(TEXT("x"), *Recent));

		// IFileManager's writer denies delete sharing, which exercises the refused-delete path on a stale file.
		const FString Held = MakeFile(TEXT("Viewport_Held.mp4.partial"), 100, 0);
		const TUniquePtr<FArchive> HeldWriter(IFileManager::Get().CreateFileWriter(*Held, FILEWRITE_Append));
		TestTrue(TEXT("Opened a writer on Viewport_Held.mp4.partial"), HeldWriter.IsValid());

		const TArray<FString> Deleted = UE::SceneCaptureToolset::Recording::SweepStalePartialRecordings(Directory);
		TestTrue(TEXT("Recent partial survives"), Exists(Recent));
		TestFalse(TEXT("Recent partial not reported"), Deleted.Contains(Recent));
		TestEqual(TEXT("Held partial reported only if it is gone"), Deleted.Contains(Held), !Exists(Held));
#if PLATFORM_WINDOWS
		const IConsoleVariable* AllowDeleteOpenFiles = IConsoleManager::Get().FindConsoleVariable(TEXT("file.allowdeleteopenfiles"));
		if (!AllowDeleteOpenFiles || !AllowDeleteOpenFiles->GetBool())
		{
			TestTrue(TEXT("Held partial survives: Windows refuses to delete a file opened without delete sharing"), Exists(Held));
		}
#endif
	});

	It("SweepKeepsPartialOwnedByLiveProcess", [this]()
	{
		const FString Recording = FPaths::Combine(Directory, TEXT("Viewport_Live.mp4"));
		const FString Partial = MakeFile(TEXT("Viewport_Live.mp4.partial"), 100, 0);
		TestTrue(TEXT("Wrote the owner sidecar"), UE::SceneCaptureToolset::Recording::WritePartialRecordingOwner(Recording,
			UE::SceneCaptureToolset::Recording::GetCurrentPartialRecordingOwner()));
		const TArray<FString> Deleted = UE::SceneCaptureToolset::Recording::SweepStalePartialRecordings(Directory);
		TestTrue(TEXT("The aged partial of a live owner survives"), Exists(Partial));
		TestTrue(TEXT("Its sidecar survives"), Exists(UE::SceneCaptureToolset::Recording::GetPartialRecordingOwnerPath(Recording)));
		TestEqual(TEXT("Nothing deleted"), Deleted.Num(), 0);
	});

	It("SweepDeletesPartialOfExitedOwner", [this]()
	{
		using namespace UE::SceneCaptureToolset::Recording;
		struct FCase
		{
			const TCHAR* Name;
			FPartialRecordingOwner Owner;
		};
		TArray<FCase> Cases;
		Cases.Add({ TEXT("Viewport_NoProcess.mp4"), FPartialRecordingOwner{ 0, 0 } });
#if PLATFORM_WINDOWS
		// This process's id with another start time stands in for an id the system has since reused.
		FPartialRecordingOwner Reused = GetCurrentPartialRecordingOwner();
		Reused.ProcessStartTime += 1;
		Cases.Add({ TEXT("Viewport_Reused.mp4"), Reused });
#endif
		TArray<FString> Expected;
		for (const FCase& Case : Cases)
		{
			const FString Recording = FPaths::Combine(Directory, Case.Name);
			Expected.Add(MakeFile(FString(Case.Name) + TEXT(".partial"), 100, 0));
			TestTrue(FString::Printf(TEXT("Wrote %s's sidecar"), Case.Name), WritePartialRecordingOwner(Recording, Case.Owner));
		}
		// A sidecar whose partial is already gone, from an owner that has exited.
		const FString Orphan = FPaths::Combine(Directory, TEXT("Viewport_Orphan.mp4"));
		TestTrue(TEXT("Wrote the orphaned sidecar"), WritePartialRecordingOwner(Orphan, FPartialRecordingOwner{ 0, 0 }));

		TArray<FString> Deleted = SweepStalePartialRecordings(Directory);
		Deleted.Sort();
		Expected.Sort();
		TestTrue(FString::Printf(TEXT("Deleted exactly the exited owners' partials: %s"), *FString::Join(Deleted, TEXT(", "))), Deleted == Expected);
		for (const FCase& Case : Cases)
		{
			TestFalse(FString::Printf(TEXT("%s's sidecar is deleted with it"), Case.Name), Exists(GetPartialRecordingOwnerPath(FPaths::Combine(Directory, Case.Name))));
		}
		TestFalse(TEXT("The orphaned sidecar is deleted"), Exists(GetPartialRecordingOwnerPath(Orphan)));
	});

	It("SweepIgnoresMissingDirectory", [this]()
	{
		const FString Missing = FPaths::Combine(Directory, TEXT("Missing"));
		TestEqual(TEXT("Nothing deleted"), UE::SceneCaptureToolset::Recording::SweepStalePartialRecordings(Missing).Num(), 0);
		TestFalse(TEXT("Directory not created"), IFileManager::Get().DirectoryExists(*Missing));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
