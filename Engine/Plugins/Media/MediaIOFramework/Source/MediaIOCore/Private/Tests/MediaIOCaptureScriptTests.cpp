// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MediaIOCaptureTestTypes.h"

#include "AsyncFunctionResult/AsyncFunctionResultVoid.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Engine/TextureRenderTarget2D.h"
#include "FileMediaOutput.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "RHI.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MediaIOTests::CaptureScript
{
	/** Runs InCall in a script frame, as a Python call does, and returns the errors it raised. */
	FString CaptureRaisedErrors(TFunction<void()>&& InCall)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(InCall));
		return Capture.GetCapturedMessage();
	}

	/** A render target of the size and format the test output asks for. */
	UTextureRenderTarget2D* MakeRenderTarget(int32 InSize = 64)
	{
		UTextureRenderTarget2D* RenderTarget = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
		RenderTarget->RenderTargetFormat = RTF_RGBA8;
		RenderTarget->InitAutoFormat(InSize, InSize);
		RenderTarget->UpdateResourceImmediate(true);
		return RenderTarget;
	}

	/** A file output of a fixed size and format, in the default state of UFileMediaOutput otherwise. */
	UFileMediaOutput* MakeOutput()
	{
		UFileMediaOutput* Output = NewObject<UFileMediaOutput>(GetTransientPackage());
		Output->bOverrideDesiredSize = true;
		Output->DesiredSize = FIntPoint(64, 64);
		Output->bOverridePixelFormat = true;
		Output->DesiredPixelFormat = EFileMediaOutputPixelFormat::B8G8R8A8;
		return Output;
	}

	/** A test capture on a file output, with a stop that completes at once, and a render target that fits the output. */
	struct FTestState
	{
		FTestState()
			: Output(MakeOutput())
			, Capture(NewObject<UMediaIOTestCapture>(GetTransientPackage()))
			, RenderTarget(MakeRenderTarget())
		{
			Capture->SetMediaOutput(Output.Get());
			Capture->bDeferStop = false;
		}

		~FTestState()
		{
			Capture->StopCapture(false);
			Capture->FinishStopping();
		}

		/** Starts the capture on the render target with an awaitable start, and returns the errors it raised. */
		FString StartAsync(TStrongObjectPtr<UAsyncFunctionResultVoid>& OutResult)
		{
			UAsyncFunctionResultVoid* StartResult = nullptr;
			// Left on, this option skips frames while Slate throttles, which the skipped-frame checks must not count.
			FMediaCaptureOptions Options;
			Options.bSkipFrameWhenRunningExpensiveTasks = false;
			FString RaisedErrors = CaptureRaisedErrors([this, &StartResult, &Options]()
			{
				StartResult = Capture->CaptureTextureRenderTarget2DAsync(RenderTarget.Get(), Options);
			});
			OutResult.Reset(StartResult);
			Deadline = FPlatformTime::Seconds() + 5.0;
			return RaisedErrors;
		}

		/** @return Whether InResult is still pending and the deadline of the last start has not passed. */
		bool IsWaiting(const TStrongObjectPtr<UAsyncFunctionResultVoid>& InResult) const
		{
			return InResult.IsValid() && !InResult->bIsComplete && FPlatformTime::Seconds() < Deadline;
		}

		TStrongObjectPtr<UFileMediaOutput> Output;
		TStrongObjectPtr<UMediaIOTestCapture> Capture;
		TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;

		/** The awaitable start the current step waits for. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> Result;

		/** An earlier awaitable start that the current one replaced. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> ReplacedResult;

		/** Until when a step waits for a result to complete. */
		double Deadline = 0.0;

		/** Until when a step keeps checking that a result stays pending. */
		double MinWaitEnd = 0.0;
	};

	/** Base of the test whose starts fail on purpose: the errors and warnings they log are not counted as failures. */
	class FCaptureLogTestBase : public FAutomationTestBase
	{
	public:
		using FAutomationTestBase::FAutomationTestBase;

		virtual bool SuppressLogErrors() override
		{
			return true;
		}

		virtual bool SuppressLogWarnings() override
		{
			return true;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOOutputScriptTest, "Plugins.MediaIO.Capture.OutputChecks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaIOOutputScriptTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaIOTests::CaptureScript;

	AddExpectedErrorPlain(TEXT("is not valid: NumberOfTextureBuffers is not valid."), EAutomationExpectedErrorFlags::Contains, 1);

	const TStrongObjectPtr<UFileMediaOutput> Output(MakeOutput());

	FString RaisedErrors = CaptureRaisedErrors([&Output]() { Output->RaiseIfInvalid(); });
	TestTrue(TEXT("A valid output raises nothing"), RaisedErrors.IsEmpty());

	Output->NumberOfTextureBuffers = 0;
	RaisedErrors = CaptureRaisedErrors([&Output]() { Output->RaiseIfInvalid(); });
	TestTrue(TEXT("An invalid output raises with its reason"), RaisedErrors.Contains(TEXT("is not valid: NumberOfTextureBuffers is not valid.")));
	Output->NumberOfTextureBuffers = 4;

	const TOptional<FIntPoint> FixedSize = Output->GetFixedRequestedSize();
	TestTrue(TEXT("An output with a size reports it"), FixedSize.IsSet() && FixedSize.GetValue() == FIntPoint(64, 64));

	Output->bOverrideDesiredSize = false;
	TestFalse(TEXT("An output that takes the size of what it captures reports no size"), Output->GetFixedRequestedSize().IsSet());

	return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FMediaIOCaptureStartErrorsTest, UE::MediaIOTests::CaptureScript::FCaptureLogTestBase, "Plugins.MediaIO.Capture.StartErrors", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaIOCaptureStartErrorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaIOTests::CaptureScript;

	FTestState State;
	UMediaIOTestCapture* Capture = State.Capture.Get();

	TestTrue(TEXT("A capture knows its media output"), Capture->GetMediaOutput() == State.Output.Get());
	TestFalse(TEXT("A stopped capture is not active"), UMediaCapture::GetActiveCaptures().Contains(Capture));
	TestTrue(TEXT("A capture never started has no errors"), Capture->GetCaptureErrors().IsEmpty());

	FMediaCaptureStats Stats = Capture->GetCaptureStats();
	TestTrue(TEXT("A capture never started has counted no frame"), Stats.NumCapturedFrames == 0 && Stats.NumDroppedFrames == 0 && Stats.NumSkippedFrames == 0);

	TArray<FMediaPlaybackInfoSection> Sections = Capture->GetCaptureInfo();
	TestEqual(TEXT("Capture info: the common section, then the implementation's"), Sections.Num(), 2);
	if (Sections.Num() == 2)
	{
		TestEqual(TEXT("Capture info: title of the common section"), Sections[0].Title, FString(TEXT("Capture")));
		TestTrue(TEXT("Capture info: the common section starts with the state"),
			Sections[0].Rows.Num() > 0 && Sections[0].Rows[0].Label == TEXT("State") && Sections[0].Rows[0].Value == TEXT("Stopped"));
		TestTrue(TEXT("Capture info: a stopped capture lists no source"),
			!Sections[0].Rows.ContainsByPredicate([](const FMediaPlaybackInfoRow& Row) { return Row.Label == TEXT("Source"); }));
		TestEqual(TEXT("Capture info: title of the implementation's section"), Sections[1].Title, FString(TEXT("Test device")));
	}

	/** Starts the capture, expects the start to raise, and returns the one error the capture then lists. */
	const auto StartAndGetError = [this, &State, Capture](const TCHAR* InWhat, const TCHAR* InExpectedText) -> FMediaErrorInfo
	{
		TStrongObjectPtr<UAsyncFunctionResultVoid> Result;
		const FString RaisedErrors = State.StartAsync(Result);
		TestTrue(FString::Printf(TEXT("%s: the start raises with a summary"), InWhat), RaisedErrors.Contains(TEXT("could not start (media output")));
		TestTrue(FString::Printf(TEXT("%s: the start raises with the reason"), InWhat), RaisedErrors.Contains(InExpectedText));
		TestTrue(FString::Printf(TEXT("%s: the start returns no result"), InWhat), !Result.IsValid());
		TestTrue(FString::Printf(TEXT("%s: the capture is stopped"), InWhat), Capture->GetState() == EMediaCaptureState::Stopped);

		const TArray<FMediaErrorInfo> Errors = Capture->GetCaptureErrors();
		TestEqual(FString::Printf(TEXT("%s: number of errors"), InWhat), Errors.Num(), 1);
		if (Errors.Num() != 1)
		{
			return FMediaErrorInfo();
		}
		TestTrue(FString::Printf(TEXT("%s: the error has the reason"), InWhat), Errors[0].Message.Contains(InExpectedText));
		return Errors[0];
	};

	State.Output->NumberOfTextureBuffers = 0;
	FMediaErrorInfo Error = StartAndGetError(TEXT("Invalid output"), TEXT("NumberOfTextureBuffers is not valid."));
	TestTrue(TEXT("Invalid output: the code is invalid settings"), Error.Code == EMediaErrorCode::InvalidSettings);
	State.Output->NumberOfTextureBuffers = 4;

	const TStrongObjectPtr<UTextureRenderTarget2D> FittingRenderTarget = State.RenderTarget;
	State.RenderTarget.Reset(MakeRenderTarget(32));
	Error = StartAndGetError(TEXT("Render target of another size"), TEXT("size doesn't match"));
	TestTrue(TEXT("Render target of another size: the code is invalid settings"), Error.Code == EMediaErrorCode::InvalidSettings);

	State.RenderTarget.Reset();
	Error = StartAndGetError(TEXT("No render target"), TEXT("The Render Target is invalid."));
	TestTrue(TEXT("No render target: the code is invalid settings"), Error.Code == EMediaErrorCode::InvalidSettings);
	State.RenderTarget = FittingRenderTarget;

	State.Capture->StartBehavior = EMediaIOTestCaptureStart::FailSilently;
	Error = StartAndGetError(TEXT("Silent failure"), TEXT("gave no reason"));
	TestTrue(TEXT("Silent failure: the code is unknown"), Error.Code == EMediaErrorCode::Unknown);

	State.Capture->StartBehavior = EMediaIOTestCaptureStart::FailWithError;
	Error = StartAndGetError(TEXT("Reported failure"), UMediaIOTestCapture::DeviceBusyMessage);
	TestTrue(TEXT("Reported failure: the code is the reported one"), Error.Code == EMediaErrorCode::DeviceUnavailable);
	TestTrue(TEXT("Reported failure: no player name or URL"), Error.PlayerName.IsNone() && Error.Url.IsEmpty());

	// A start that works forgets the errors of the one before.
	State.Capture->StartBehavior = EMediaIOTestCaptureStart::Preparing;
	TestTrue(TEXT("A start left preparing returns true"), Capture->CaptureTextureRenderTarget2D(State.RenderTarget.Get(), FMediaCaptureOptions()));
	TestTrue(TEXT("A new start forgets the earlier errors"), Capture->GetCaptureErrors().IsEmpty());
	TestTrue(TEXT("A preparing capture is active"), UMediaCapture::GetActiveCaptures().Contains(Capture));

	Sections = Capture->GetCaptureInfo();
	if (Sections.Num() > 0)
	{
		const FMediaPlaybackInfoRow* SizeRow = Sections[0].Rows.FindByPredicate([](const FMediaPlaybackInfoRow& Row) { return Row.Label == TEXT("Size"); });
		TestTrue(TEXT("Capture info: a started capture lists its size"), SizeRow != nullptr && SizeRow->Value == TEXT("64x64"));
		const FMediaPlaybackInfoRow* ErrorsRow = Sections[0].Rows.FindByPredicate([](const FMediaPlaybackInfoRow& Row) { return Row.Label == TEXT("Errors"); });
		TestTrue(TEXT("Capture info: no errors after a start that works"), ErrorsRow != nullptr && ErrorsRow->Value == TEXT("0") && ErrorsRow->Status == EMediaPlaybackInfoStatus::Normal);
	}

	// What is captured stops fitting the output while the capture runs
	const TStrongObjectPtr<UTextureRenderTarget2D> SmallRenderTarget(MakeRenderTarget(32));
	TestFalse(TEXT("An update to a render target of another size is refused"), Capture->UpdateTextureRenderTarget2D(SmallRenderTarget.Get()));
	TestTrue(TEXT("A refused update stops the capture"), Capture->GetState() == EMediaCaptureState::Stopped);
	const TArray<FMediaErrorInfo> UpdateErrors = Capture->GetCaptureErrors();
	TestTrue(TEXT("A refused update lists why"),
		UpdateErrors.Num() == 1 && UpdateErrors[0].Code == EMediaErrorCode::InvalidSettings && UpdateErrors[0].Message.Contains(TEXT("size doesn't match")));
	TestFalse(TEXT("A capture is not active once stopped"), UMediaCapture::GetActiveCaptures().Contains(Capture));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOCaptureStartAsyncTest, "Plugins.MediaIO.Capture.StartAsync", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaIOCaptureStartAsyncTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaIOTests::CaptureScript;

	const TSharedRef<FTestState> State = MakeShared<FTestState>();

	// The start refused during a deferred stop: the capture's warning and the raised error.
	AddExpectedErrorPlain(TEXT("still stopping"), EAutomationExpectedErrorFlags::Contains, 0);

	// A capturing capture reads its render target every frame, and the null RHI gives it none.
	const bool bCanCapture = !GUsingNullRHI;
	if (!bCanCapture)
	{
		AddInfo(TEXT("No RHI: the steps that need a capturing capture are skipped."));
	}

	if (bCanCapture)
	{
		// A capture that is capturing when the start returns
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				State->Capture->StartBehavior = EMediaIOTestCaptureStart::Capturing;
				const FString RaisedErrors = State->StartAsync(State->Result);
				TestTrue(TEXT("A start that works raises nothing"), RaisedErrors.IsEmpty());
				TestTrue(TEXT("A start that works returns a result that completes later"), State->Result.IsValid() && !State->Result->bIsComplete);
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				if (State->IsWaiting(State->Result))
				{
					return false;
				}
				TestTrue(TEXT("A capturing capture completes the start without error"),
					State->Result.IsValid() && State->Result->bIsComplete && State->Result->Error.IsEmpty());
				State->Deadline = FPlatformTime::Seconds() + 5.0;
				return true;
			}));

		// The test capture is never ready to output, so every frame is skipped
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				const FMediaCaptureStats Stats = State->Capture->GetCaptureStats();
				if (Stats.NumSkippedFrames == 0 && FPlatformTime::Seconds() < State->Deadline)
				{
					return false;
				}
				TestTrue(TEXT("Frames an output is not ready for count as skipped"), Stats.NumSkippedFrames > 0);
				TestTrue(TEXT("Skipped frames are not captured or dropped"), Stats.NumCapturedFrames == 0 && Stats.NumDroppedFrames == 0);

				State->Capture->StopCapture(false);
				TestTrue(TEXT("Stopping keeps the frame counts"), State->Capture->GetCaptureStats().NumSkippedFrames >= Stats.NumSkippedFrames);

				State->Capture->StartBehavior = EMediaIOTestCaptureStart::Preparing;
				State->StartAsync(State->Result);
				TestTrue(TEXT("A new start resets the frame counts"), State->Capture->GetCaptureStats().NumSkippedFrames == 0);
				State->Capture->StopCapture(false);

				// A capture stopped before the awaited start, which was capturing when it returned, could complete
				State->Capture->StartBehavior = EMediaIOTestCaptureStart::Capturing;
				State->StartAsync(State->Result);
				State->Capture->StopCapture(false);
				State->Capture->StartBehavior = EMediaIOTestCaptureStart::Preparing;
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				if (State->IsWaiting(State->Result))
				{
					return false;
				}
				TestTrue(TEXT("A start that returned capturing completes without error even when the capture is stopped at once"),
					State->Result.IsValid() && State->Result->bIsComplete && State->Result->Error.IsEmpty());

				// The same for a start that was preparing, then capturing and stopped between two ticks
				State->StartAsync(State->Result);
				State->Capture->FinishPreparing(true);
				State->Capture->StopCapture(false);
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				if (State->IsWaiting(State->Result))
				{
					return false;
				}
				TestTrue(TEXT("A start that was capturing for less than a tick completes without error"),
					State->Result.IsValid() && State->Result->bIsComplete && State->Result->Error.IsEmpty());
				return true;
			}));
	}

	// A capture that stays preparing, then fails with a reported error
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			State->Capture->StartBehavior = EMediaIOTestCaptureStart::Preparing;
			const FString RaisedErrors = State->StartAsync(State->Result);
			TestTrue(TEXT("A start left preparing raises nothing"), RaisedErrors.IsEmpty());
			State->MinWaitEnd = FPlatformTime::Seconds() + 0.3;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (FPlatformTime::Seconds() < State->MinWaitEnd)
			{
				return false;
			}
			TestTrue(TEXT("The start stays pending while the capture is preparing"), State->Result.IsValid() && !State->Result->bIsComplete);
			State->Capture->FinishPreparing(false);
			State->Deadline = FPlatformTime::Seconds() + 5.0;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaiting(State->Result))
			{
				return false;
			}
			TestTrue(TEXT("A failed preparation fails the start"), State->Result.IsValid() && State->Result->bIsComplete);
			if (State->Result.IsValid())
			{
				TestTrue(TEXT("A failed preparation fails with a summary"), State->Result->Error.Contains(TEXT("could not start (media output")));
				TestTrue(TEXT("A failed preparation fails with the reported error"), State->Result->Error.Contains(UMediaIOTestCapture::DeviceBusyMessage));
			}
			const TArray<FMediaErrorInfo> Errors = State->Capture->GetCaptureErrors();
			TestTrue(TEXT("A failed preparation lists the reported error"),
				Errors.Num() == 1 && Errors[0].Code == EMediaErrorCode::DeviceUnavailable && Errors[0].Message == UMediaIOTestCapture::DeviceBusyMessage);

			// A stop while preparing
			State->StartAsync(State->Result);
			State->Capture->StopCapture(false);
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaiting(State->Result))
			{
				return false;
			}
			TestTrue(TEXT("A stop while preparing fails the start"),
				State->Result.IsValid() && State->Result->bIsComplete && State->Result->Error.Contains(TEXT("stopped before it was capturing")));

			// A second start while the first is preparing
			State->StartAsync(State->ReplacedResult);
			State->StartAsync(State->Result);
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (State->IsWaiting(State->ReplacedResult))
			{
				return false;
			}
			TestTrue(TEXT("A second start fails the first one"),
				State->ReplacedResult.IsValid() && State->ReplacedResult->bIsComplete && State->ReplacedResult->Error.Contains(TEXT("started again")));
			TestTrue(TEXT("The second start is pending"), State->Result.IsValid() && !State->Result->bIsComplete);
			State->Capture->StopCapture(false);

			// A start while a deferred stop is still in progress
			State->Capture->bDeferStop = true;
			State->StartAsync(State->ReplacedResult);
			const FString RaisedErrors = State->StartAsync(State->Result);
			TestTrue(TEXT("A start during a deferred stop raises"), RaisedErrors.Contains(TEXT("still stopping")));
			TestTrue(TEXT("A start during a deferred stop returns no result"), !State->Result.IsValid());
			TestTrue(TEXT("A refused start leaves the capture finishing its stop"), State->Capture->GetState() == EMediaCaptureState::StopRequested);
			const TArray<FMediaErrorInfo> Errors = State->Capture->GetCaptureErrors();
			TestTrue(TEXT("A start during a deferred stop lists the device as unavailable"), Errors.Num() == 1 && Errors[0].Code == EMediaErrorCode::DeviceUnavailable);
			State->Capture->FinishStopping();
			State->Deadline = FPlatformTime::Seconds() + 5.0;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if ((State->Capture->GetState() != EMediaCaptureState::Stopped || State->IsWaiting(State->ReplacedResult)) && FPlatformTime::Seconds() < State->Deadline)
			{
				return false;
			}
			TestTrue(TEXT("The deferred stop completes"), State->Capture->GetState() == EMediaCaptureState::Stopped);
			TestTrue(TEXT("The start the refused one replaced fails"), State->ReplacedResult.IsValid() && State->ReplacedResult->bIsComplete && !State->ReplacedResult->Error.IsEmpty());

			State->Capture->bDeferStop = false;
			const FString RaisedErrors = State->StartAsync(State->Result);
			TestTrue(TEXT("A start once the capture is stopped raises nothing"), RaisedErrors.IsEmpty());
			TestTrue(TEXT("A start once the capture is stopped is pending"), State->Result.IsValid() && State->Capture->GetState() == EMediaCaptureState::Preparing);
			State->Capture->StopCapture(false);
			return true;
		}));

	if (bCanCapture)
	{
		// A capture that prepares, captures, then stops by itself
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				State->StartAsync(State->Result);
				State->Capture->FinishPreparing(true);
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				if (State->IsWaiting(State->Result))
				{
					return false;
				}
				TestTrue(TEXT("The start completes once the capture is capturing"),
					State->Result.IsValid() && State->Result->bIsComplete && State->Result->Error.IsEmpty());
				TestTrue(TEXT("A capturing capture has no errors"), State->Capture->GetCaptureErrors().IsEmpty());

				IConsoleManager::Get().ProcessUserConsoleInput(TEXT("MediaIO.SimulateError"), *GLog, nullptr);
				State->Deadline = FPlatformTime::Seconds() + 5.0;
				return true;
			}));

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
			{
				if (State->Capture->GetState() != EMediaCaptureState::Stopped && FPlatformTime::Seconds() < State->Deadline)
				{
					return false;
				}
				TestTrue(TEXT("A capture that fails while capturing stops"), State->Capture->GetState() == EMediaCaptureState::Stopped);
				const TArray<FMediaErrorInfo> Errors = State->Capture->GetCaptureErrors();
				TestTrue(TEXT("A capture that stopped by itself still lists why"), Errors.Num() == 1 && Errors[0].Message.Contains(TEXT("MediaIO.SimulateError")));
				return true;
			}));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
