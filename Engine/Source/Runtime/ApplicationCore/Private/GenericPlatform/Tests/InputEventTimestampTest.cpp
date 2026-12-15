// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GenericPlatform/InputEventTimestamp.h"
#include "GenericPlatform/GameThreadInputEventConsumer.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "GenericPlatform/GenericPlatformInputEvent.h"

#include "Containers/Array.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Templates/SharedPointer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::InputEventTimestampTest::Private
{
	// Records the order of handler calls and the timestamp an input event built inside each call would get.
	class FTimestampRecordingMessageHandler final : public FGenericApplicationMessageHandler
	{
	public:
		struct FRecordedCall
		{
			const TCHAR* Name;
			uint64 Timestamp;
		};

		TArray<FRecordedCall> Calls;

		virtual bool OnKeyDown(const int32 KeyCode, const uint32 CharacterCode, const bool IsRepeat) override
		{
			Calls.Add({ TEXT("KeyDown"), FInputEventTimestampScope::GetTimestampForNewEvent() });
			return true;
		}

		virtual bool OnTouchStarted(const TSharedPtr<FGenericWindow>& Window, const FVector2D& Location, float Force, int32 TouchIndex, FPlatformUserId PlatformUserId, FInputDeviceId DeviceId) override
		{
			Calls.Add({ TEXT("TouchStarted"), FInputEventTimestampScope::GetTimestampForNewEvent() });
			return true;
		}
	};
}

using namespace UE::InputEventTimestampTest::Private;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputEventTimestampScopeTest,
	"System.Runtime.ApplicationCore.InputEventTimestamp.Scope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FInputEventTimestampScopeTest::RunTest(const FString& /*Parameters*/)
{
	FScopedCVar<bool> EnableOSTimestamps(TEXT("Input.UseOSEventTimestamps"), true);

	const uint64 Now = FPlatformTime::Cycles64();
	const uint64 Earlier = Now - 2000;
	const uint64 Later = Now - 1000;

	const uint64 BeforeUnscoped = FPlatformTime::Cycles64();
	TestTrue(TEXT("Without a scope, events are stamped with the current time"), FInputEventTimestampScope::GetTimestampForNewEvent() >= BeforeUnscoped);

	{
		FInputEventTimestampScope Outer(Earlier);
		TestEqual(TEXT("Inside a scope, events carry the OS time"), FInputEventTimestampScope::GetTimestampForNewEvent(), Earlier);

		{
			FInputEventTimestampScope Inner(Later);
			TestEqual(TEXT("The innermost scope wins"), FInputEventTimestampScope::GetTimestampForNewEvent(), Later);
		}
		TestEqual(TEXT("Closing a scope restores the outer time"), FInputEventTimestampScope::GetTimestampForNewEvent(), Earlier);

		{
			// An inner event with no OS time must not inherit the outer event's time.
			const uint64 BeforeUnknown = FPlatformTime::Cycles64();
			FInputEventTimestampScope Unknown(0);
			TestTrue(TEXT("A scope without an OS time falls back to the current time"), FInputEventTimestampScope::GetTimestampForNewEvent() >= BeforeUnknown);
		}
	}

	{
		const uint64 BeforeFuture = FPlatformTime::Cycles64();
		FInputEventTimestampScope Future(BeforeFuture + FPlatformTime::SecondsToCycles64(60.0));
		const uint64 Stamped = FInputEventTimestampScope::GetTimestampForNewEvent();
		TestTrue(TEXT("A time after now is rejected in favor of the current time"), Stamped >= BeforeFuture && Stamped <= FPlatformTime::Cycles64());
	}

	return true;
}

// Input that reaches the queue late (touch) but happened first must be dispatched first, carrying its own time.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputEventTimestampConsumerOrderTest,
	"System.Runtime.ApplicationCore.InputEventTimestamp.ConsumerOrdersByOSTime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FInputEventTimestampConsumerOrderTest::RunTest(const FString& /*Parameters*/)
{
	FScopedCVar<bool> EnableOSTimestamps(TEXT("Input.UseOSEventTimestamps"), true);

	const TSharedRef<FTimestampRecordingMessageHandler> Handler = MakeShared<FTimestampRecordingMessageHandler>();
	FGameThreadInputEventConsumer Consumer(Handler);

	const uint64 Now = FPlatformTime::Cycles64();
	const uint64 TouchTime = Now - 2000;
	const uint64 KeyTime = Now - 1000;

	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = KeyTime;
		Event.Payload.Emplace<FInputEventKeyDown>(FInputEventKeyDown{ /*KeyCode*/ 65, /*CharacterCode*/ 'A', /*bRepeat*/ false });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = TouchTime;
		FInputEventTouch Touch;
		Touch.Phase = ETouchEventPhase::Started;
		Event.Payload.Emplace<FInputEventTouch>(MoveTemp(Touch));
		Consumer.EnqueueEvent(MoveTemp(Event));
	}

	Consumer.ProcessQueuedEvents();

	if (!TestEqual(TEXT("Both events were dispatched"), Handler->Calls.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("The touch, which happened first, is dispatched first"), FString(Handler->Calls[0].Name), FString(TEXT("TouchStarted")));
	TestEqual(TEXT("The touch carries its OS time"), Handler->Calls[0].Timestamp, TouchTime);
	TestEqual(TEXT("The key carries its OS time"), Handler->Calls[1].Timestamp, KeyTime);
	TestTrue(TEXT("No scope leaks out of the replay"), FInputEventTimestampScope::GetTimestampForNewEvent() >= Now);

	return true;
}

// Disabled, stamping is unchanged from before OS timestamps: platform scopes are ignored, and the input thread's replay
// does not impose its capture time on the events Slate builds.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputEventTimestampDisabledTest,
	"System.Runtime.ApplicationCore.InputEventTimestamp.DisabledKeepsDispatchTime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FInputEventTimestampDisabledTest::RunTest(const FString& /*Parameters*/)
{
	FScopedCVar<bool> DisableOSTimestamps(TEXT("Input.UseOSEventTimestamps"), false);

	const uint64 Now = FPlatformTime::Cycles64();
	{
		FInputEventTimestampScope PlatformScope(Now - 1000);
		TestTrue(TEXT("A platform scope is ignored"), FInputEventTimestampScope::GetTimestampForNewEvent() >= Now);
	}

	const TSharedRef<FTimestampRecordingMessageHandler> Handler = MakeShared<FTimestampRecordingMessageHandler>();
	FGameThreadInputEventConsumer Consumer(Handler);
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = Now - 1000;
		Event.Payload.Emplace<FInputEventKeyDown>(FInputEventKeyDown{ /*KeyCode*/ 65, /*CharacterCode*/ 'A', /*bRepeat*/ false });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}
	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("The key was dispatched"), Handler->Calls.Num(), 1))
	{
		TestTrue(TEXT("Slate stamps the replayed event at dispatch, as before"), Handler->Calls[0].Timestamp >= Now);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
