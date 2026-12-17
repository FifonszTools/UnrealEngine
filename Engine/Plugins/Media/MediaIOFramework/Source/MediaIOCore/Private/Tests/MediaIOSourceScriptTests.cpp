// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MediaIOSourceTestTypes.h"

#include "Blueprint/ScriptExceptionCapture.h"
#include "Misc/AutomationTest.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MediaIOSourceTestTypes)

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace UE::MediaIOTests::Source
{
	/** Asks InSource for its detected configuration in a script frame, as a Python call does, and returns the errors it raised. */
	FString GetDetectedConfiguration(const UCaptureCardMediaSource& InSource, FMediaIOConfiguration& OutConfiguration)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext([&InSource, &OutConfiguration]()
		{
			OutConfiguration = InSource.GetLastDetectedConfigurationOrRaise();
		});
		return Capture.GetCapturedMessage();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOSourceDetectedConfigurationTest, "Plugins.MediaIO.Source.DetectedConfiguration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOSourceDetectedConfigurationTest::RunTest(const FString&)
{
	using namespace UE::MediaIOTests::Source;

	// A raised script error is also logged: once before a detection and once after it is cleared.
	const TCHAR* const NothingDetected = TEXT("No configuration was detected for media source");
	AddExpectedErrorPlain(NothingDetected, EAutomationExpectedErrorFlags::Contains, 2);

	const TStrongObjectPtr<UMediaIOTestCaptureCardSource> Source(NewObject<UMediaIOTestCaptureCardSource>(GetTransientPackage()));
	FMediaIOConfiguration Read;

	TestFalse(TEXT("A source no player has opened has no detected configuration"), Source->HasLastDetectedConfiguration());
	TestTrue(TEXT("Reading it raises"), GetDetectedConfiguration(*Source, Read).Contains(NothingDetected));

	FMediaIOConfiguration Detected;
	Detected.bIsInput = true;
	Detected.MediaMode.Resolution = FIntPoint(1920, 1080);
	Detected.MediaMode.FrameRate = FFrameRate(30, 1);
	Detected.MediaMode.DeviceModeIdentifier = 9;
	Source->SetLastDetectedConfiguration(Detected);

	TestTrue(TEXT("A source has the configuration its player detected"), Source->HasLastDetectedConfiguration());
	TestTrue(TEXT("Reading it raises nothing"), GetDetectedConfiguration(*Source, Read).IsEmpty());
	TestTrue(TEXT("It is the detected one"), Read.MediaMode.DeviceModeIdentifier == 9 && Read.MediaMode.Resolution == FIntPoint(1920, 1080) && Read.MediaMode.FrameRate == FFrameRate(30, 1));

	Source->ClearLastDetectedConfiguration();
	TestFalse(TEXT("The detected configuration is forgotten when the player closes"), Source->HasLastDetectedConfiguration());
	TestTrue(TEXT("Reading it raises again"), GetDetectedConfiguration(*Source, Read).Contains(NothingDetected));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
