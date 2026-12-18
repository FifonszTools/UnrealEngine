// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/ParallelFor.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HDRHelper.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHDROutputDeviceCompatibilityTest,
	"System.RenderCore.HDR.OutputDeviceCompatibility",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FHDROutputDeviceCompatibilityTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* OutputDevice = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HDR.Display.OutputDevice"));
	IConsoleVariable* ColorGamut = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HDR.Display.ColorGamut"));
	IConsoleVariable* MaxLuminance = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HDR.Display.MaxLuminance"));
	if (!TestNotNull(TEXT("Output device CVar"), OutputDevice) ||
		!TestNotNull(TEXT("Color gamut CVar"), ColorGamut) ||
		!TestNotNull(TEXT("Peak luminance CVar"), MaxLuminance))
	{
		return false;
	}

	const int32 OriginalOutputDevice = OutputDevice->GetInt();
	const int32 OriginalColorGamut = ColorGamut->GetInt();
	const int32 OriginalMaxLuminance = MaxLuminance->GetInt();
	ON_SCOPE_EXIT
	{
		OutputDevice->SetWithCurrentPriority(OriginalOutputDevice);
		ColorGamut->SetWithCurrentPriority(OriginalColorGamut);
	};

	const int32 DeprecatedValues[] = { 1, 4, 6 };
	for (int32 DeprecatedValue : DeprecatedValues)
	{
		// The warning is logged once per process, so earlier queries may already have emitted it; ignore it here.
		AddExpectedMessage(FString::Printf(TEXT("r.HDR.Display.OutputDevice=%d is deprecated"), DeprecatedValue),
			ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, false);
	}

	// Device 1 switches to sRGB. The legacy 2000 nit values keep their encodings.
	const int32 ExpectedFormats[] = { 0, 0, 2, 3, 3, 5, 5, 7, 8, 9 };
	for (int32 ConfiguredGamut : { static_cast<int32>(EDisplayColorGamut::sRGB_D65), static_cast<int32>(EDisplayColorGamut::Rec2020_D65) })
	{
		ColorGamut->SetWithCurrentPriority(ConfiguredGamut);
		for (int32 LegacyValue = 0; LegacyValue < UE_ARRAY_COUNT(ExpectedFormats); ++LegacyValue)
		{
			OutputDevice->SetWithCurrentPriority(LegacyValue);
			// Exercise concurrent warn-once calls for crashes or races; this loop has no result assertions.
			ParallelFor(128, [](int32 Index)
			{
				HDRGetDefaultDisplayOutputFormat();
			});
			TestEqual(FString::Printf(TEXT("Resolved output device %d"), LegacyValue),
				static_cast<int32>(HDRGetDefaultDisplayOutputFormat()), ExpectedFormats[LegacyValue]);
			TestEqual(FString::Printf(TEXT("Output device %d preserves configured color gamut %d"), LegacyValue, ConfiguredGamut),
				static_cast<int32>(HDRGetDefaultDisplayColorGamut()), ConfiguredGamut);
			TestEqual(TEXT("Resolving does not overwrite the requested value"), OutputDevice->GetInt(), LegacyValue);
		}
	}

	// Exercise repeated warn-once calls for stability; warning counts are not asserted.
	for (int32 Repeat = 0; Repeat < 128; ++Repeat)
	{
		for (int32 DeprecatedValue : DeprecatedValues)
		{
			OutputDevice->SetWithCurrentPriority(DeprecatedValue);
			HDRGetDefaultDisplayOutputFormat();
		}
	}

	OutputDevice->SetWithCurrentPriority(-1);
	TestEqual(TEXT("Negative output devices clamp to sRGB"),
		static_cast<int32>(HDRGetDefaultDisplayOutputFormat()), 0);
	OutputDevice->SetWithCurrentPriority(10);
	TestEqual(TEXT("Out-of-range output devices clamp to the last capture format"),
		static_cast<int32>(HDRGetDefaultDisplayOutputFormat()), 9);
	TestEqual(TEXT("Output device resolution preserves peak luminance"), MaxLuminance->GetInt(), OriginalMaxLuminance);
	return true;
}

#if PLATFORM_WINDOWS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWindowsHDROutputDeviceSelectionTest,
	"System.RenderCore.HDR.WindowsOutputDeviceSelection",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FWindowsHDROutputDeviceSelectionTest::RunTest(const FString& Parameters)
{
	// Windows selects PQ / Rec2020 independently of the connected display and its peak luminance.
	for (uint32 DisplayNitLevel : { 1000u, 2000u })
	{
		EDisplayOutputFormat ChosenFormat = EDisplayOutputFormat::SDR_sRGB;
		EDisplayColorGamut ChosenGamut = EDisplayColorGamut::sRGB_D65;
		FPlatformMisc::ChooseHDRDeviceAndColorGamut(0, DisplayNitLevel, ChosenFormat, ChosenGamut);
		TestEqual(FString::Printf(TEXT("Platform HDR output device at %u nits"), DisplayNitLevel),
			static_cast<int32>(ChosenFormat), static_cast<int32>(EDisplayOutputFormat::HDR_ST2084));
		TestEqual(FString::Printf(TEXT("Platform HDR color gamut at %u nits"), DisplayNitLevel),
			static_cast<int32>(ChosenGamut), static_cast<int32>(EDisplayColorGamut::Rec2020_D65));
	}
	return true;
}

#endif // PLATFORM_WINDOWS

#endif // WITH_DEV_AUTOMATION_TESTS
