// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/TextureRenderTarget2D.h"
#include "MediaCapture.h"
#include "MediaErrorInfo.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "NDIMediaOutput.h"
#include "Tests/NDIMediaTestRuntime.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNDIMediaCaptureStartFailureReasonTest, "System.Plugins.NDIMedia.Capture.StartFailureReason", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNDIMediaCaptureStartFailureReasonTest::RunTest(const FString& Parameters)
{
	if (!UE::NDIMedia::Tests::GetLoadedRuntimeOrSkip(*this))
	{
		return true;
	}

	// Two outputs with the same source name: the runtime refuses the second.
	const FString SourceName = FString::Printf(TEXT("UE NDIMedia Reason Test %s"), *FGuid::NewGuid().ToString());
	const auto MakeOutput = [&SourceName]()
	{
		UNDIMediaOutput* MediaOutput = NewObject<UNDIMediaOutput>(GetTransientPackage());
		MediaOutput->SourceName = SourceName;
		MediaOutput->bOverrideDesiredSize = true;
		MediaOutput->DesiredSize = FIntPoint(64, 64);
		return MediaOutput;
	};
	const TStrongObjectPtr<UNDIMediaOutput> FirstOutput(MakeOutput());
	const TStrongObjectPtr<UNDIMediaOutput> SecondOutput(MakeOutput());

	const TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget(NewObject<UTextureRenderTarget2D>(GetTransientPackage()));
	RenderTarget->InitCustomFormat(64, 64, PF_B8G8R8A8, false);
	RenderTarget->UpdateResourceImmediate(true);

	const TStrongObjectPtr<UMediaCapture> FirstCapture(FirstOutput->CreateMediaCapture());
	const TStrongObjectPtr<UMediaCapture> SecondCapture(SecondOutput->CreateMediaCapture());
	if (!FirstCapture.IsValid() || !SecondCapture.IsValid())
	{
		AddError(TEXT("An NDI Media Output did not create a capture."));
		return false;
	}
	ON_SCOPE_EXIT
	{
		FirstCapture->StopCapture(false);
		SecondCapture->StopCapture(false);
	};

	if (!TestTrue(TEXT("The first capture starts"), FirstCapture->CaptureTextureRenderTarget2D(RenderTarget.Get(), FMediaCaptureOptions())))
	{
		return false;
	}

	AddExpectedErrorPlain(TEXT("A source of the same name has already been created"), EAutomationExpectedErrorFlags::Contains, 1);
	TestFalse(TEXT("A second capture with the same source name does not start"), SecondCapture->CaptureTextureRenderTarget2D(RenderTarget.Get(), FMediaCaptureOptions()));

	const TArray<FMediaErrorInfo> Errors = SecondCapture->GetCaptureErrors();
	if (TestEqual(TEXT("The capture that did not start lists one error"), Errors.Num(), 1))
	{
		TestTrue(TEXT("The error says the source is in use"), Errors[0].Code == EMediaErrorCode::DeviceUnavailable);
		TestTrue(TEXT("The error names the source"), Errors[0].Message.Contains(SourceName));
	}
	TestTrue(TEXT("The first capture lists no error"), FirstCapture->GetCaptureErrors().IsEmpty());
	TestTrue(TEXT("The first capture is still capturing"), FirstCapture->GetState() == EMediaCaptureState::Capturing);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
