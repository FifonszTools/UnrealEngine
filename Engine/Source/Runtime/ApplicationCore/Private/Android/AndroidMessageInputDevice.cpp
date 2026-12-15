// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Android/AndroidMessageInputDevice.h"

#if USE_ANDROID_INPUT

#include "CoreGlobals.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "GenericPlatform/InputDeviceRegistry.h"
#include "GenericPlatform/InputEventTimestamp.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"

#ifndef ANDROID_GAMEPAD_TRIGGER_THRESHOLD
	#define ANDROID_GAMEPAD_TRIGGER_THRESHOLD	0.30f
#endif

extern bool AndroidEnableInputDeviceListener;

using namespace GameControllerMapping;

static int32 GAndroidInputDeviceThreadSafe = 1;
static FAutoConsoleVariableRef CVarAndroidInputDeviceThreadSafe(
	TEXT("Android.Input.InputThreadSafe"),
	GAndroidInputDeviceThreadSafe,
	TEXT("Whether the native Android input device (touch, keyboard, mouse, gamepad, motion, gestures) declares InputThreadSafe affinity,\n")
	TEXT("so that the dedicated input thread polls it when input.UseInputThread is enabled. The device reads this once at creation"),
	ECVF_ReadOnly);

// Android key code to character maps for the deferred keyboard-message drain.
static TCHAR CharMap[] =
{
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	L'0',
	L'1',
	L'2',
	L'3',
	L'4',
	L'5',
	L'6',
	L'7',
	L'8',
	L'9',
	L'*',
	L'#',
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	L'a',
	L'b',
	L'c',
	L'd',
	L'e',
	L'f',
	L'g',
	L'h',
	L'i',
	L'j',
	L'k',
	L'l',
	L'm',
	L'n',
	L'o',
	L'p',
	L'q',
	L'r',
	L's',
	L't',
	L'u',
	L'v',
	L'w',
	L'x',
	L'y',
	L'z',
	L',',
	L'.',
	0,
	0,
	0,
	0,
	L'\t',
	L' ',
	0,
	0,
	0,
	L'\n',
	L'\b',
	L'`',
	L'-',
	L'=',
	L'[',
	L']',
	L'\\',
	L';',
	L'\'',
	L'/',
	L'@',
	0,
	0,
	0,   // *Camera* focus
	L'+',
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	L'0',
	L'1',
	L'2',
	L'3',
	L'4',
	L'5',
	L'6',
	L'7',
	L'8',
	L'9',
	L'/',
	L'*',
	L'-',
	L'+',
	L'.',
	L',',
	L'\n',
	L'=',
	L'(',
	L')',
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0
};

static TCHAR CharMapShift[] =
{
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	L')',
	L'!',
	L'@',
	L'#',
	L'$',
	L'%',
	L'^',
	L'&',
	L'*',
	L'(',
	L'*',
	L'#',
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	L'A',
	L'B',
	L'C',
	L'D',
	L'E',
	L'F',
	L'G',
	L'H',
	L'I',
	L'J',
	L'K',
	L'L',
	L'M',
	L'N',
	L'O',
	L'P',
	L'Q',
	L'R',
	L'S',
	L'T',
	L'U',
	L'V',
	L'W',
	L'X',
	L'Y',
	L'Z',
	L'<',
	L'>',
	0,
	0,
	0,
	0,
	L'\t',
	L' ',
	0,
	0,
	0,
	L'\n',
	L'\b',
	L'~',
	L'_',
	L'+',
	L'{',
	L'}',
	L'|',
	L':',
	L'\"',
	L'?',
	L'@',
	0,
	0,
	0,   // *Camera* focus
	L'+',
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	L'0',
	L'1',
	L'2',
	L'3',
	L'4',
	L'5',
	L'6',
	L'7',
	L'8',
	L'9',
	L'/',
	L'*',
	L'-',
	L'+',
	L'.',
	L',',
	L'\n',
	L'=',
	L'(',
	L')',
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0
};

TSharedRef<FAndroidMessageInputDevice> FAndroidMessageInputDevice::Create(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	return MakeShareable(new FAndroidMessageInputDevice(InMessageHandler));
}

FAndroidMessageInputDevice::FAndroidMessageInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
	: MessageHandler(InMessageHandler)
	, ThreadAffinity(GAndroidInputDeviceThreadSafe != 0 ? EInputDeviceThreadAffinity::InputThreadSafe : EInputDeviceThreadAffinity::GameThreadOnly)
{
}

void FAndroidMessageInputDevice::SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	MessageHandler = InMessageHandler;
}

void FAndroidMessageInputDevice::SendPlatformInputEvents()
{
	// Dispatch outside the lock: a slow handler (a touch that rebuilds UI) would otherwise block the Java UI
	// thread in QueueGestureInput long enough to ANR.
	TArray<FResolvedTouch> Touches;
	TArray<FAndroidInputInterface::MouseData> MouseEvents;
	TArray<FDeferredAndroidMessage> KeyMessages;
	TArray<FResolvedGesture> Gestures;
	{
		FScopeLock Lock(&FAndroidInputInterface::TouchInputCriticalSection);

		ResolveTouchEvents(Touches);

		Exchange(MouseEvents, FAndroidInputInterface::MouseDataStack);

		Exchange(KeyMessages, FAndroidInputInterface::DeferredMessages);
		FAndroidInputInterface::DeferredMessageQueueDroppedCount = 0;

		ResolveGestures(Gestures);
	}

	// Gestures drain last, in the same order as the previous dispatch code.
	DispatchTouchEvents(Touches);
	DispatchMouseEvents(MouseEvents);
	DispatchKeyEvents(KeyMessages);
	DispatchGestures(Gestures);
}

void FAndroidMessageInputDevice::SendControllerEvents()
{
	// See SendPlatformInputEvents for why the dispatch happens after the lock is released.
	TArray<FGamepadEvent> GamepadEvents;
	TArray<FAndroidInputInterface::MotionData> MotionEvents;
	{
		FScopeLock Lock(&FAndroidInputInterface::TouchInputCriticalSection);

		CollectGamepadEvents(GamepadEvents);
		Exchange(MotionEvents, FAndroidInputInterface::MotionDataStack);
	}

	DispatchGamepadEvents(GamepadEvents);
	DispatchMotionEvents(MotionEvents);
}

void FAndroidMessageInputDevice::ResolveTouchEvents(TArray<FResolvedTouch>& OutTouches)
{
	OutTouches.Reserve(FAndroidInputInterface::TouchInputStack.Num());

	for (int i = 0; i < FAndroidInputInterface::TouchInputStack.Num(); ++i)
	{
		// some special inputs has -1 as their device id (e.g. scrcpy inputs)
		// use default touchscreen instead to handle their inputs
		FInputDeviceId TouchInputDeviceId = IPlatformInputDeviceMapper::Get().GetDefaultInputDevice();

		FAndroidInputDeviceInfo* TouchDeviceInfo = nullptr;
		TouchInput Touch = FAndroidInputInterface::TouchInputStack[i];
		TSharedPtr<FGenericWindow> TouchWindow;
		if (Touch.InputDeviceId.IsValid())
		{
			TouchInputDeviceId = Touch.InputDeviceId;
			if (TWeakPtr<FGenericWindow>* WindowWeak = FAndroidInputInterface::InputMappedSurfaces.Find(TouchInputDeviceId))
			{
				TouchWindow = WindowWeak->Pin();
			}
			else
			{
				// Fall back to the primary window that the game thread publishes on window creation.
				// Do not read the application's Windows array off the game thread.
				TouchWindow = FAndroidInputInterface::PrimaryWindow.Pin();
			}
		}
		else if (Touch.DeviceId > 0)
		{
			TouchDeviceInfo = FAndroidInputInterface::InputDeviceInfoMap.Find(Touch.DeviceId);
			if (TouchDeviceInfo == nullptr)
			{
				continue;
			}

			// The first touch validates a pending touch screen. This can run on the input thread, which
			// adds no new risk: JoystickAxisEvent and JoystickButtonEvent already run the same
			// MapControllerToPlayer path on the Android event thread, and the device mapper sends its
			// connection delegates to the game thread.
			if (AndroidEnableInputDeviceListener && TouchDeviceInfo->DeviceState == MappingState::ToValidate)
			{
				TouchDeviceInfo->DeviceState = MappingState::Valid;

				if (TouchDeviceInfo->IsExternal == false)
				{
					// It's the built-in touch screen, map it to the default input device id which is already bound to the primary user id.
					FInputDeviceId InputDeviceId = FAndroidInputInterface::InternalDeviceIdMappings.MapDefaultInputDevice(TouchDeviceInfo->Descriptor);
					check(InputDeviceId != INPUTDEVICEID_NONE);
				}
				else
				{
					FAndroidInputInterface::MapControllerToPlayer(TouchDeviceInfo->Descriptor, EInputDeviceConnectionState::Connected);
				}

				UE_LOGF(LogAndroid, Log, "Touch Screen state changed to Valid, DeviceId = %d", Touch.DeviceId);

				FAndroidInputInterface::DumpInputDevices();
			}

			TouchInputDeviceId = FAndroidInputInterface::InternalDeviceIdMappings.FindDeviceId(TouchDeviceInfo->Descriptor);

			if (TouchInputDeviceId == INPUTDEVICEID_NONE)
			{
				continue;
			}
		}

		IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
		FPlatformUserId PlatformUserId = DeviceMapper.GetUserForInputDevice(TouchInputDeviceId);

		OutTouches.Add({ MoveTemp(TouchWindow), Touch.Position, Touch.Handle, PlatformUserId, TouchInputDeviceId, Touch.Type, Touch.EventCycles });
	}

	FAndroidInputInterface::TouchInputStack.Empty(0);
}

void FAndroidMessageInputDevice::DispatchTouchEvents(TConstArrayView<FResolvedTouch> Touches)
{
	for (const FResolvedTouch& Touch : Touches)
	{
		FInputEventTimestampScope TimestampScope(Touch.EventCycles);

		// The Started event carries the window, and Slate uses it for the touch-down hit-test. There is no
		// ambient touched-window state to update.
		switch (Touch.Type)
		{
		case TouchBegan:
			MessageHandler->OnTouchStarted(Touch.Window, Touch.Position, 1.0f, Touch.Handle, Touch.UserId, Touch.InputDeviceId);
			break;
		case TouchEnded:
			MessageHandler->OnTouchEnded(Touch.Position, Touch.Handle, Touch.UserId, Touch.InputDeviceId);
			break;
		case TouchMoved:
			MessageHandler->OnTouchMoved(Touch.Position, 1.0f, Touch.Handle, Touch.UserId, Touch.InputDeviceId);
			break;
		}
	}
}

void FAndroidMessageInputDevice::CollectGamepadEvents(TArray<FGamepadEvent>& OutEvents)
{
	// Clear on every path, so toggles from a disallowed or skipped poll are not replayed later.
	ON_SCOPE_EXIT
	{
		for (TPair<FInputDeviceId, FAndroidGamepadDeviceMapping>& Pair : FAndroidInputInterface::GameControllerDataMap)
		{
			FMemory::Memset(Pair.Value.ButtonToggledSincePoll, 0);
		}
	};

	if (!FAndroidInputInterface::bAllowControllers)
	{
		return;
	}

	// Extract differences in new and old states and send messages
	for (TPair<int32, FAndroidInputDeviceInfo>& KVPair : FAndroidInputInterface::InputDeviceInfoMap)
	{
		const FAndroidInputDeviceInfo& DeviceInfo = KVPair.Value;
		// Skip unassigned or invalid controllers (treat first one as special case)
		if ((DeviceInfo.DeviceState != MappingState::Valid) || (DeviceInfo.DeviceType != InputDeviceType::GameController))
		{
			continue;
		}

		const FInputDeviceId InputDeviceId = FAndroidInputInterface::InternalDeviceIdMappings.FindDeviceId(DeviceInfo.Descriptor);
		check(InputDeviceId != INPUTDEVICEID_NONE);

		FAndroidGamepadDeviceMapping* DeviceData = FAndroidInputInterface::GameControllerDataMap.Find(InputDeviceId);
		if (DeviceData == nullptr || !DeviceData->DeviceConfig.IsValid())
		{
			// The protection here is for some very rare cases, with only 1 PS5 controller connected, the OS will report
			// two game controllers and one of them is a false game controller without a name and descriptor. It will generate
			// touch inputs and thus be validated as a touch screen and not allocating corresponding device data.
			// I only met the case when the game was running at a extremely low FPS with a debugger attached.
			continue;
		}
		FAndroidControllerData& OldControllerState = DeviceData->OldControllerData;
		FAndroidControllerData& NewControllerState = DeviceData->NewControllerData;

		IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
		FPlatformUserId UserId = DeviceMapper.GetUserForInputDevice(InputDeviceId);

		auto AddAnalog = [&OutEvents, UserId, InputDeviceId](FGamepadKeyNames::Type Key, float Value)
		{
			OutEvents.Add({ FGamepadEvent::EType::Analog, Key, UserId, InputDeviceId, Value, false });
		};
		auto AddButton = [&OutEvents, UserId, InputDeviceId](FGamepadEvent::EType Type, FGamepadKeyNames::Type Key, bool bIsRepeat)
		{
			OutEvents.Add({ Type, Key, UserId, InputDeviceId, 0.0f, bIsRepeat });
		};

		// Send controller events any time we have a large enough input threshold similarly to PC/Console (see: XInputInterface.cpp)
		const float RepeatDeadzone = 0.24f;

		if (NewControllerState.LXAnalog != OldControllerState.LXAnalog || FMath::Abs(NewControllerState.LXAnalog) >= RepeatDeadzone)
		{
			AddAnalog(FGamepadKeyNames::LeftAnalogX, NewControllerState.LXAnalog);
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 1] = NewControllerState.LXAnalog >= RepeatDeadzone;
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 0] = NewControllerState.LXAnalog <= -RepeatDeadzone;
		}
		if (NewControllerState.LYAnalog != OldControllerState.LYAnalog || FMath::Abs(NewControllerState.LYAnalog) >= RepeatDeadzone)
		{
			//LOGD("    Sending updated LeftAnalogY value of %f", NewControllerState.LYAnalog);
			AddAnalog(FGamepadKeyNames::LeftAnalogY, NewControllerState.LYAnalog);
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 2] = NewControllerState.LYAnalog >= RepeatDeadzone;
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 3] = NewControllerState.LYAnalog <= -RepeatDeadzone;
		}
		if (NewControllerState.RXAnalog != OldControllerState.RXAnalog || FMath::Abs(NewControllerState.RXAnalog) >= RepeatDeadzone)
		{
			//LOGD("    Sending updated RightAnalogX value of %f", NewControllerState.RXAnalog);
			AddAnalog(FGamepadKeyNames::RightAnalogX, NewControllerState.RXAnalog);
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 5] = NewControllerState.RXAnalog >= RepeatDeadzone;
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 4] = NewControllerState.RXAnalog <= -RepeatDeadzone;
		}
		if (NewControllerState.RYAnalog != OldControllerState.RYAnalog || FMath::Abs(NewControllerState.RYAnalog) >= RepeatDeadzone)
		{
			//LOGD("    Sending updated RightAnalogY value of %f", NewControllerState.RYAnalog);
			AddAnalog(FGamepadKeyNames::RightAnalogY, NewControllerState.RYAnalog);
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 6] = NewControllerState.RYAnalog >= RepeatDeadzone;
			NewControllerState.ButtonStates[MAX_NUM_PHYSICAL_CONTROLLER_BUTTONS + 7] = NewControllerState.RYAnalog <= -RepeatDeadzone;
		}

		DeviceConfig_SPtr DeviceConfigPtr = DeviceData->DeviceConfig.Pin();
		check(DeviceConfigPtr.IsValid());
		const bool UseTriggerThresholdForClick = DeviceConfigPtr->TriggersUseThresholdForClick;
		if (NewControllerState.LTAnalog != OldControllerState.LTAnalog)
		{
			//LOGD("    Sending updated LeftTriggerAnalog value of %f", NewControllerState.LTAnalog);
			AddAnalog(FGamepadKeyNames::LeftTriggerAnalog, NewControllerState.LTAnalog);

			if (UseTriggerThresholdForClick)
			{
				// Handle the trigger theshold "virtual" button state
				//check(IndexToKeyNameMap[10] == FGamepadKeyNames::LeftTriggerThreshold);
				NewControllerState.ButtonStates[10] = NewControllerState.LTAnalog >= ANDROID_GAMEPAD_TRIGGER_THRESHOLD;
			}
		}
		if (NewControllerState.RTAnalog != OldControllerState.RTAnalog)
		{
			//LOGD("    Sending updated RightTriggerAnalog value of %f", NewControllerState.RTAnalog);
			AddAnalog(FGamepadKeyNames::RightTriggerAnalog, NewControllerState.RTAnalog);

			if (UseTriggerThresholdForClick)
			{
				// Handle the trigger theshold "virtual" button state
				//check(IndexToKeyNameMap[11] == FGamepadKeyNames::RightTriggerThreshold);
				NewControllerState.ButtonStates[11] = NewControllerState.RTAnalog >= ANDROID_GAMEPAD_TRIGGER_THRESHOLD;
			}
		}

		if (UseTriggerThresholdForClick)
		{
			// The analog threshold owns these buttons, so trigger key events between polls must not replay as a tap.
			DeviceData->ButtonToggledSincePoll[10] = false;
			DeviceData->ButtonToggledSincePoll[11] = false;
		}

		const double CurrentTime = FPlatformTime::Seconds();

		// For each button check against the previous state and send the correct message if any
		for (int32 ButtonIndex = 0; ButtonIndex < MAX_NUM_CONTROLLER_BUTTONS; ButtonIndex++)
		{
			if (NewControllerState.ButtonStates[ButtonIndex] != OldControllerState.ButtonStates[ButtonIndex])
			{
				if (NewControllerState.ButtonStates[ButtonIndex])
				{
					//LOGD("    Sending joystick button down %d (first)", ButtonMapping[ButtonIndex]);
					AddButton(FGamepadEvent::EType::ButtonPressed, FAndroidInputInterface::ButtonMapping[ButtonIndex], false);
				}
				else
				{
					//LOGD("    Sending joystick button up %d", ButtonMapping[ButtonIndex]);
					AddButton(FGamepadEvent::EType::ButtonReleased, FAndroidInputInterface::ButtonMapping[ButtonIndex], false);
				}

				if (NewControllerState.ButtonStates[ButtonIndex])
				{
					// This button was pressed - set the button's NextRepeatTime to the InitialButtonRepeatDelay
					NewControllerState.NextRepeatTime[ButtonIndex] = CurrentTime + FAndroidInputInterface::InitialButtonRepeatDelay;
				}
			}
			else if (DeviceData->ButtonToggledSincePoll[ButtonIndex])
			{
				// The button went the other way and back since the last poll (a quick tap, or a quick re-press).
				const FGamepadKeyNames::Type Key = FAndroidInputInterface::ButtonMapping[ButtonIndex];
				if (NewControllerState.ButtonStates[ButtonIndex])
				{
					AddButton(FGamepadEvent::EType::ButtonReleased, Key, false);
					AddButton(FGamepadEvent::EType::ButtonPressed, Key, false);
					NewControllerState.NextRepeatTime[ButtonIndex] = CurrentTime + FAndroidInputInterface::InitialButtonRepeatDelay;
				}
				else
				{
					AddButton(FGamepadEvent::EType::ButtonPressed, Key, false);
					AddButton(FGamepadEvent::EType::ButtonReleased, Key, false);
				}
			}
			else if (NewControllerState.ButtonStates[ButtonIndex] && NewControllerState.NextRepeatTime[ButtonIndex] <= CurrentTime)
			{
				// Send button repeat events
				AddButton(FGamepadEvent::EType::ButtonPressed, FAndroidInputInterface::ButtonMapping[ButtonIndex], true);

				// Set the button's NextRepeatTime to the ButtonRepeatDelay
				NewControllerState.NextRepeatTime[ButtonIndex] = CurrentTime + FAndroidInputInterface::ButtonRepeatDelay;
			}
		}

		// FAndroidInputInterface::Tick sends the controller vibration on the game thread. A polled
		// method must not make blocking JNI calls.

		// Update the state for next time
		OldControllerState = NewControllerState;
	}
}

void FAndroidMessageInputDevice::DispatchGamepadEvents(TConstArrayView<FGamepadEvent> Events)
{
	for (const FGamepadEvent& Event : Events)
	{
		switch (Event.Type)
		{
		case FGamepadEvent::EType::Analog:
			MessageHandler->OnControllerAnalog(Event.Key, Event.UserId, Event.InputDeviceId, Event.AnalogValue);
			break;
		case FGamepadEvent::EType::ButtonPressed:
			MessageHandler->OnControllerButtonPressed(Event.Key, Event.UserId, Event.InputDeviceId, Event.bIsRepeat);
			break;
		case FGamepadEvent::EType::ButtonReleased:
			MessageHandler->OnControllerButtonReleased(Event.Key, Event.UserId, Event.InputDeviceId, Event.bIsRepeat);
			break;
		}
	}
}

void FAndroidMessageInputDevice::DispatchMotionEvents(TConstArrayView<FAndroidInputInterface::MotionData> MotionEvents)
{
	for (const FAndroidInputInterface::MotionData& motion_data : MotionEvents)
	{
		MessageHandler->OnMotionDetected(
			motion_data.Tilt, motion_data.RotationRate,
			motion_data.Gravity, motion_data.Acceleration,
			0);
	}
}

void FAndroidMessageInputDevice::DispatchMouseEvents(TConstArrayView<FAndroidInputInterface::MouseData> MouseEvents)
{
	for (const FAndroidInputInterface::MouseData& mouse_data : MouseEvents)
	{
		switch (mouse_data.EventType)
		{
			case FAndroidInputInterface::MouseEventType::MouseMove:
				// The absolute position travels in the event. The handler applies it to the platform
				// cursor on the game thread (at replay when the input pipeline is on), in order with the
				// button events below. Do not touch ICursor from here: it is game-thread state with no lock.
				MessageHandler->OnMouseMove(FVector2D(mouse_data.AbsoluteX, mouse_data.AbsoluteY));
				MessageHandler->OnRawMouseMove(mouse_data.DeltaX, mouse_data.DeltaY);
				break;

			case FAndroidInputInterface::MouseEventType::MouseWheel:
				MessageHandler->OnMouseWheel(mouse_data.WheelDelta);
				break;

			// Android button events carry no position. The overloads without a position read the cursor
			// on the game thread at dispatch time, after the handler applies the move above.
			case FAndroidInputInterface::MouseEventType::MouseButtonDown:
				MessageHandler->OnMouseDown(nullptr, mouse_data.Button);
				break;

			case FAndroidInputInterface::MouseEventType::MouseButtonUp:
				MessageHandler->OnMouseUp(mouse_data.Button);
				break;
		}
	}
}

void FAndroidMessageInputDevice::DispatchKeyEvents(TConstArrayView<FDeferredAndroidMessage> KeyMessages)
{
	for (const FDeferredAndroidMessage& DeferredMessage : KeyMessages)
	{
		FInputEventTimestampScope TimestampScope(DeferredMessage.EventCycles);

		const TCHAR Char = DeferredMessage.KeyEventData.modifier & AMETA_SHIFT_ON ? CharMapShift[DeferredMessage.KeyEventData.keyId] : CharMap[DeferredMessage.KeyEventData.keyId];
		const bool bModKey = DeferredMessage.KeyEventData.modifier & (AMETA_CTRL_ON | AMETA_ALT_ON | AMETA_META_ON);  // Windows / Command key

		switch (DeferredMessage.messageType)
		{

			case MessageType_KeyDown:
				MessageHandler->OnKeyDown(DeferredMessage.KeyEventData.keyId, Char, DeferredMessage.KeyEventData.isRepeat);
				if (!bModKey)
				{
					MessageHandler->OnKeyChar(Char, DeferredMessage.KeyEventData.isRepeat);
				}
				break;

			case MessageType_KeyUp:

				MessageHandler->OnKeyUp(DeferredMessage.KeyEventData.keyId, Char, false);
				break;
		}
	}
}

void FAndroidMessageInputDevice::ResolveGestures(TArray<FResolvedGesture>& OutGestures)
{
	IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();

	// Resolve an Android device ID to FInputDeviceId via the same InputDeviceInfoMap +
	// InternalDeviceIdMappings path used by touch input. Non-positive IDs (e.g. -1 from
	// scrcpy) use the default input device. Positive IDs not in the device info map
	// return INPUTDEVICEID_NONE so the caller can discard the event.
	auto ResolveDeviceId = [&DeviceMapper](int32 AndroidDeviceId) -> FInputDeviceId
	{
		if (AndroidDeviceId <= 0)
		{
			return DeviceMapper.GetDefaultInputDevice();
		}
		FAndroidInputDeviceInfo* DeviceInfo = FAndroidInputInterface::InputDeviceInfoMap.Find(AndroidDeviceId);
		if (DeviceInfo)
		{
			return FAndroidInputInterface::InternalDeviceIdMappings.FindDeviceId(DeviceInfo->Descriptor);
		}
		return INPUTDEVICEID_NONE;
	};

	// Dispatch the deferred releases for discrete gestures (Tap, Flick) that reached their gate frame.
	// EvaluateKeyMapState then had one full game-thread tick to read the non-zero press value.
	for (auto It = PendingDiscreteGestureReleases.CreateIterator(); It; ++It)
	{
		if (GFrameCounter < It->EarliestDispatchFrame)
		{
			continue;
		}

		FInputDeviceId InputDeviceId = ResolveDeviceId(It->Release.DeviceId);
		if (InputDeviceId != INPUTDEVICEID_NONE)
		{
			FPlatformUserId UserId = DeviceMapper.GetUserForInputDevice(InputDeviceId);
			OutGestures.Add({ It->Release.GestureType, EGesturePhase::Ended, It->Release.Delta, UserId, InputDeviceId });
		}
		It.RemoveCurrent();
	}

	for (const GestureInput& Gesture : FAndroidInputInterface::GestureInputStack)
	{
		FInputDeviceId InputDeviceId = ResolveDeviceId(Gesture.DeviceId);
		if (InputDeviceId == INPUTDEVICEID_NONE)
		{
			continue;
		}
		FPlatformUserId UserId = DeviceMapper.GetUserForInputDevice(InputDeviceId);

		// Convert gesture values to match software gesture output.
		FVector2D ConvertedDelta = Gesture.Delta;

		switch (Gesture.GestureType)
		{
		case EGestureEvent::Magnify:
		{
			// Each update is one sample's log ratio; UPlayerInput sums whatever a game frame receives, so a
			// poll rate above the frame rate loses nothing. Begin and end carry no span change.
			const bool bIsUpdate = Gesture.Phase == EGesturePhase::Update;
			ConvertedDelta = FVector2D(bIsUpdate ? UE::Input::PinchSpanRatioToAxisValue(Gesture.Delta.X) : 0.0, 0.0);
			break;
		}

		case EGestureEvent::Flick:
		{
			float VelocityMagnitude = FMath::Sqrt(static_cast<float>(Gesture.Delta.X * Gesture.Delta.X + Gesture.Delta.Y * Gesture.Delta.Y));
			double RadianAngle = FMath::Atan2(-Gesture.Delta.Y, Gesture.Delta.X);
			float Angle = static_cast<float>(FRotator::ClampAxis(FMath::RadiansToDegrees(RadianAngle)));
			ConvertedDelta = FVector2D(Angle, VelocityMagnitude);
			break;
		}

		default:
			break;
		}

		OutGestures.Add({ Gesture.GestureType, Gesture.Phase, ConvertedDelta, UserId, InputDeviceId });

		// For discrete (one-shot) gestures, defer the release so that Enhanced Input sees the press for
		// one full game-thread frame. A press produced on the game thread (input thread off, or the
		// game-thread poll before the drain) drains in the same frame, so the release can go out from
		// the next frame. A press produced on the input thread drains in the next frame, so the release
		// must wait one frame more, or the press and the release would drain and cancel in the same
		// frame. Only the game thread writes GFrameCounter. A read from another thread can be one frame
		// late, which is harmless.
		const bool bIsDiscreteGesture = (Gesture.GestureType == EGestureEvent::Tap || Gesture.GestureType == EGestureEvent::Flick);
		if (bIsDiscreteGesture && Gesture.Phase == EGesturePhase::Started)
		{
			FPendingGestureRelease Deferred;
			Deferred.Release.DeviceId = Gesture.DeviceId;
			Deferred.Release.GestureType = Gesture.GestureType;
			Deferred.Release.Phase = EGesturePhase::Ended;
			Deferred.Release.Delta = FVector2D::ZeroVector;
			Deferred.EarliestDispatchFrame = GFrameCounter + (IsInGameThread() ? 1 : 2);
			PendingDiscreteGestureReleases.Add(Deferred);
		}
	}

	FAndroidInputInterface::GestureInputStack.Reset();
}

void FAndroidMessageInputDevice::DispatchGestures(TConstArrayView<FResolvedGesture> Gestures)
{
	for (const FResolvedGesture& Gesture : Gestures)
	{
		switch (Gesture.Phase)
		{
		case EGesturePhase::Started:
			MessageHandler->OnNativeGestureBegin(Gesture.GestureType, Gesture.Delta, 0.0f, false, Gesture.UserId, Gesture.InputDeviceId);
			break;
		case EGesturePhase::Update:
			MessageHandler->OnNativeGestureUpdate(Gesture.GestureType, Gesture.Delta, 0.0f, false, Gesture.UserId, Gesture.InputDeviceId);
			break;
		case EGesturePhase::Ended:
			MessageHandler->OnNativeGestureEnd(Gesture.GestureType, Gesture.Delta, 0.0f, false, Gesture.UserId, Gesture.InputDeviceId);
			break;
		default:
			break;
		}
	}
}

#endif // USE_ANDROID_INPUT
