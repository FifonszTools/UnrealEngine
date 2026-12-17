// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MediaIOCaptureTestTypes.h"

#include "Engine/TextureRenderTarget2D.h"
#include "FileMediaOutput.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "RHI.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MediaIOCaptureTestTypes)

const TCHAR* const UMediaIOTestCapture::DeviceBusyMessage = TEXT("The test device is busy.");

void UMediaIOTestCapture::FinishPreparing(bool bInSucceeded)
{
	if (bInSucceeded)
	{
		SetState(EMediaCaptureState::Capturing);
	}
	else
	{
		ReportCaptureError(EMediaErrorCode::DeviceUnavailable, DeviceBusyMessage);
		SetState(EMediaCaptureState::Error);
	}
}

void UMediaIOTestCapture::FinishStopping()
{
	if (PendingStop.IsSet())
	{
		PendingStop->SetValue();
		PendingStop.Reset();
	}
}

void UMediaIOTestCapture::BeginDestroy()
{
	Super::BeginDestroy();

	// A promise must not be destroyed unfulfilled, and the base class stops the capture when it is destroyed.
	FinishStopping();
}

TFuture<void> UMediaIOTestCapture::StopCapture_Future()
{
	FinishStopping();
	PendingStop.Emplace();
	return PendingStop->GetFuture();
}

void UMediaIOTestCapture::GetCaptureInfoSections(TArray<FMediaPlaybackInfoSection>& OutSections) const
{
	OutSections.Emplace_GetRef(TEXT("Test device")).AddRow(TEXT("Port"), TEXT("1"));
}

bool UMediaIOTestCapture::InitializeCapture()
{
	switch (StartBehavior)
	{
	case EMediaIOTestCaptureStart::Preparing:
		return true;
	case EMediaIOTestCaptureStart::Capturing:
		SetState(EMediaCaptureState::Capturing);
		return true;
	case EMediaIOTestCaptureStart::FailWithError:
		ReportCaptureError(EMediaErrorCode::DeviceUnavailable, DeviceBusyMessage);
		return false;
	default:
		return false;
	}
}

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MediaIOTests::Capture
{
	/** A test capture on a file output, which takes the size of what it captures, and a render target to capture. */
	struct FTestState
	{
		FTestState()
			: Output(NewObject<UFileMediaOutput>(GetTransientPackage()))
			, Capture(NewObject<UMediaIOTestCapture>(GetTransientPackage()))
			, RenderTarget(NewObject<UTextureRenderTarget2D>(GetTransientPackage()))
		{
			// The format of the render target, so that the start has nothing to convert or to warn about.
			Output->bOverridePixelFormat = true;
			Output->DesiredPixelFormat = EFileMediaOutputPixelFormat::B8G8R8A8;
			Capture->SetMediaOutput(Output.Get());

			RenderTarget->RenderTargetFormat = RTF_RGBA8;
			RenderTarget->InitAutoFormat(64, 64);
			RenderTarget->UpdateResourceImmediate(true);
		}

		~FTestState()
		{
			Capture->StopCapture(false);
			Capture->FinishStopping();
		}

		/** Starts the capture on the render target. */
		bool Start()
		{
			return Capture->CaptureTextureRenderTarget2D(RenderTarget.Get(), FMediaCaptureOptions());
		}

		/** Starts a capture of one frame that stops by itself, and ends its preparation. */
		bool StartOneFrame()
		{
			FMediaCaptureOptions Options;
			Options.bAutostopOnCapture = true;
			Options.NumberOfFramesToCapture = 1;
			// Left on, this option holds frames back while Slate throttles.
			Options.bSkipFrameWhenRunningExpensiveTasks = false;

			const bool bStarted = Capture->CaptureTextureRenderTarget2D(RenderTarget.Get(), Options);
			Capture->FinishPreparing(true);
			Deadline = FPlatformTime::Seconds() + 5.0;
			return bStarted;
		}

		/** @return Whether the capture is still capturing and the deadline has not passed. */
		bool IsWaitingForAutostop() const
		{
			return Capture->GetState() == EMediaCaptureState::Capturing && FPlatformTime::Seconds() < Deadline;
		}

		/** Starts the capture while its previous stop is still in progress, then lets that stop complete. */
		void StartDuringStop()
		{
			NumStopsBeforeStart = Capture->GetNumCompletedStops();
			bStartAccepted = Start();
			Capture->FinishStopping();
			Deadline = FPlatformTime::Seconds() + 5.0;
		}

		/** @return Whether the stop that was in progress during the start has not completed yet and the deadline has not passed. */
		bool IsWaitingForStopDuringStart() const
		{
			return Capture->GetNumCompletedStops() == NumStopsBeforeStart && FPlatformTime::Seconds() < Deadline;
		}

		/** Stops the capture and lets the stop complete. */
		void Stop()
		{
			Capture->StopCapture(false);
			Capture->FinishStopping();
			Deadline = FPlatformTime::Seconds() + 5.0;
		}

		/** @return Whether the capture is not stopped yet and the deadline has not passed. */
		bool IsWaitingForStop() const
		{
			return Capture->GetState() != EMediaCaptureState::Stopped && FPlatformTime::Seconds() < Deadline;
		}

		/** @return Whether the capture is in the state the start made during the stop asked for: running if it was accepted. */
		bool IsStartHonored() const
		{
			return !bStartAccepted || Capture->GetState() != EMediaCaptureState::Stopped;
		}

		TStrongObjectPtr<UFileMediaOutput> Output;
		TStrongObjectPtr<UMediaIOTestCapture> Capture;
		TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;

		/** What the start made during a stop returned. */
		bool bStartAccepted = false;

		/** How many stops had completed before the start made during a stop. */
		int32 NumStopsBeforeStart = 0;

		/** Until when a step waits for the capture to be stopped. */
		double Deadline = 0.0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOCaptureStartDuringStopTest, "Plugins.MediaIO.Capture.StartDuringStop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaIOCaptureStartDuringStopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaIOTests::Capture;

	// The two starts made during a stop are refused today, with this error.
	AddExpectedErrorPlain(TEXT("start it again once its state is Stopped"), EAutomationExpectedErrorFlags::Contains, 2);

	const TSharedRef<FTestState> State = MakeShared<FTestState>();

	TestTrue(TEXT("A first start is accepted"), State->Start());
	TestTrue(TEXT("The capture is preparing"), State->Capture->GetState() == EMediaCaptureState::Preparing);

	// Starting again stops the running capture first, and that stop is not finished when the start goes on.
	State->StartDuringStop();

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaitingForStopDuringStart())
			{
				return false;
			}
			TestTrue(TEXT("The stop of the running capture completes"), State->Capture->GetNumCompletedStops() > State->NumStopsBeforeStart);
			TestTrue(TEXT("A start accepted on a running capture is not ended when the stop of that capture completes"), State->IsStartHonored());
			State->Stop();
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaitingForStop())
			{
				return false;
			}
			TestTrue(TEXT("The capture is stopped"), State->Capture->GetState() == EMediaCaptureState::Stopped);
			TestTrue(TEXT("A start once the capture is stopped is accepted"), State->Start());

			// The same with the stop asked for by the caller
			State->Capture->StopCapture(false);
			State->StartDuringStop();
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaitingForStopDuringStart())
			{
				return false;
			}
			TestTrue(TEXT("The stop asked for by the caller completes"), State->Capture->GetNumCompletedStops() > State->NumStopsBeforeStart);
			TestTrue(TEXT("A start accepted right after a stop is not ended when that stop completes"), State->IsStartHonored());
			State->Stop();
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaitingForStop())
			{
				return false;
			}
			TestTrue(TEXT("The capture is stopped at the end"), State->Capture->GetState() == EMediaCaptureState::Stopped);
			return true;
		}));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOCaptureAutostopTest, "Plugins.MediaIO.Capture.AutostopOnSecondRun", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaIOCaptureAutostopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaIOTests::Capture;

	// A capturing capture reads its render target every frame, and the null RHI gives it none.
	if (GUsingNullRHI)
	{
		AddInfo(TEXT("No RHI: the test is skipped."));
		return true;
	}

	const TSharedRef<FTestState> State = MakeShared<FTestState>();

	// The same capture object twice: each run stops by itself once its frame is requested.
	for (int32 RunNumber = 1; RunNumber <= 2; ++RunNumber)
	{
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, RunNumber]() -> bool
			{
				TestTrue(FString::Printf(TEXT("Run %d: the start is accepted"), RunNumber), State->StartOneFrame());
				TestTrue(FString::Printf(TEXT("Run %d: the capture is capturing"), RunNumber), State->Capture->GetState() == EMediaCaptureState::Capturing);
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, RunNumber]() -> bool
			{
				if (State->IsWaitingForAutostop())
				{
					return false;
				}
				// The test capture stops only when the test says so, so a capture that stopped by itself is still stopping.
				TestTrue(FString::Printf(TEXT("Run %d: a capture of one frame stops by itself"), RunNumber), State->Capture->GetState() == EMediaCaptureState::StopRequested);
				State->Stop();
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, RunNumber]() -> bool
			{
				if (State->IsWaitingForStop())
				{
					return false;
				}
				TestTrue(FString::Printf(TEXT("Run %d: the capture is stopped"), RunNumber), State->Capture->GetState() == EMediaCaptureState::Stopped);
				return true;
			}));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
