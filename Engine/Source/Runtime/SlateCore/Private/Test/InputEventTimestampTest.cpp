// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Input/Events.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_APPLICATION_CORE

#include "GenericPlatform/InputEventTimestamp.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateInputEventTimestampTest,
	"Slate.InputEvent.UsesPlatformEventTimestamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSlateInputEventTimestampTest::RunTest(const FString& /*Parameters*/)
{
	FScopedCVar<bool> EnableOSTimestamps(TEXT("Input.UseOSEventTimestamps"), true);

	const uint64 OSTime = FPlatformTime::Cycles64() - 1000;

	FPointerEvent Touch;
	FKeyEvent Key;
	{
		FInputEventTimestampScope TimestampScope(OSTime);
		Touch = FPointerEvent(FInputDeviceId::CreateFromInternalId(0), /*PointerIndex*/ 0, FVector2f(10.f, 20.f), FVector2f(10.f, 20.f), /*Force*/ 1.0f, /*bPressLeftMouseButton*/ true);
		Key = FKeyEvent(EKeys::A, FModifierKeysState(), /*UserIndex*/ 0, /*bIsRepeat*/ false, /*CharacterCode*/ 'A', /*KeyCode*/ 65);
	}

	TestEqual(TEXT("A pointer event built in the scope carries the OS time"), Touch.GetEventTimestamp(), OSTime);
	TestEqual(TEXT("A key event built in the scope carries the OS time"), Key.GetEventTimestamp(), OSTime);

	// Slate re-targets pointer events through these copies; they must not re-stamp.
	const FPointerEvent Moved(Touch, FVector2f(30.f, 40.f), FVector2f(10.f, 20.f));
	TestEqual(TEXT("The alter-position copy keeps the OS time"), Moved.GetEventTimestamp(), OSTime);

	const FPointerEvent Translated = FPointerEvent::MakeTranslatedEvent(Touch, FVirtualPointerPosition(FVector2f(1.f, 2.f), FVector2f(0.f, 0.f)));
	TestEqual(TEXT("MakeTranslatedEvent keeps the OS time"), Translated.GetEventTimestamp(), OSTime);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_APPLICATION_CORE
