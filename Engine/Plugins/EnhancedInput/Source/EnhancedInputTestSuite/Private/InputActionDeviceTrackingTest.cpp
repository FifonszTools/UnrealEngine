// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EnhancedPlayerInput.h"
#include "GameFramework/PlayerController.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "InputKeyEventArgs.h"
#include "InputModifiers.h"
#include "InputTestFramework.h"
#include "InputTriggers.h"
#include "Misc/AutomationTest.h"

namespace UE::EnhancedInput::ActionDeviceTrackingTest
{
	constexpr auto TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter;
	constexpr float TickDelta = 1.f / 60.f;

	const FName ContextName = TEXT("DeviceTrackingContext");
	const FName ActionAName = TEXT("DeviceTrackingActionA");
	const FName ActionBName = TEXT("DeviceTrackingActionB");

	bool HasOnlySource(TConstArrayView<FInputActionSource> Sources, FInputActionSource Expected)
	{
		return Sources.Num() == 1 && Sources[0] == Expected;
	}

	void SendKeyEvent(UControllablePlayer& Data, const FKey& Key, EInputEvent Event, FInputDeviceId DeviceId, float AmountDepressed = 1.0f)
	{
		FInputKeyEventArgs Args(nullptr, DeviceId, Key, Event, AmountDepressed, false, 0);
		Data.PlayerInput->InputKey(Args);
	}

	void SendAnalogEvent(UControllablePlayer& Data, const FKey& Key, float Delta, FInputDeviceId DeviceId)
	{
		FInputKeyEventArgs Args(nullptr, DeviceId, Key, Delta, TickDelta, 1, 0);
		Data.PlayerInput->InputKey(Args);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingBasicTest, "Input.ActionDeviceTracking.BasicAndMultiDevice", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingBasicTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	FScopedInputConsoleVariable Reconcile(TEXT("EnhancedInput.ReconcileRemovedMappingDelegates"), 1);
	UWorld* World = AnEmptyWorld();
	UControllablePlayer& Data = AControllablePlayer(World);
	TestTrue(TEXT("Controllable Player is valid"), Data.IsValid());

	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnInputAction(Data, ActionBName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::W);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Gamepad_FaceButton_Bottom);
	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::SpaceBar);

	const UInputAction* ActionA = FInputTestHelper::FindAction(Data, ActionAName);
	const UInputAction* ActionB = FInputTestHelper::FindAction(Data, ActionBName);
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();

	const FInputDeviceId Device0 = FInputDeviceId::CreateFromInternalId(10);
	const FInputDeviceId Device1 = FInputDeviceId::CreateFromInternalId(20);

	TestTrue(TEXT("No sources initially"), PlayerInput->GetActiveInputSourcesForAction(ActionA).IsEmpty());
	TestTrue(TEXT("Null action returns empty view"), PlayerInput->GetActiveInputSourcesForAction(nullptr).IsEmpty());

	SendKeyEvent(Data, EKeys::W, IE_Pressed, Device0);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("ActionA triggered"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Keyboard drives ActionA"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {Device0, EInputActionPointerType::None}));
	TestTrue(TEXT("ActionB is idle"), PlayerInput->GetActiveInputSourcesForAction(ActionB).IsEmpty());

	SendKeyEvent(Data, EKeys::W, IE_Released, Device0);
	InputIsTicked(Data, TickDelta);
	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Pressed, Device1);
	SendKeyEvent(Data, EKeys::SpaceBar, IE_Pressed, Device0);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Only the gamepad now drives ActionA"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {Device1, EInputActionPointerType::None}));
	TestTrue(TEXT("Keyboard drives ActionB independently"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionB), {Device0, EInputActionPointerType::None}));

	AnInputContextIsRemovedFromAPlayer(Data, ContextName);
	ControlMappingsAreRebuiltPreservingState(Data);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Removing the context completes ActionA"), FInputTestHelper::TestCompleted(Data, ActionAName));
	TestTrue(TEXT("Completion retains the gamepad source"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {Device1, EInputActionPointerType::None}));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("ActionA clears after context removal"), PlayerInput->GetActiveInputSourcesForAction(ActionA).IsEmpty());
	TestTrue(TEXT("ActionB clears after context removal"), PlayerInput->GetActiveInputSourcesForAction(ActionB).IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingHoldAndReleaseTest, "Input.ActionDeviceTracking.HoldAndReleaseTriggers", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingHoldAndReleaseTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UWorld* World = AnEmptyWorld();
	UControllablePlayer& Data = AControllablePlayer(World);
	TestTrue(TEXT("Controllable Player is valid"), Data.IsValid());

	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnInputAction(Data, ActionBName, EInputActionValueType::Boolean);

	UInputTriggerHold* HoldTrigger = NewObject<UInputTriggerHold>();
	HoldTrigger->HoldTimeThreshold = 0.1f;
	HoldTrigger->bIsOneShot = true;
	ATriggerIsAppliedToAnAction(Data, HoldTrigger, ActionAName);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::E);

	UInputTriggerReleased* ReleaseTrigger = NewObject<UInputTriggerReleased>();
	ATriggerIsAppliedToAnAction(Data, ReleaseTrigger, ActionBName);
	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::Q);

	const UInputAction* ActionA = FInputTestHelper::FindAction(Data, ActionAName);
	const UInputAction* ActionB = FInputTestHelper::FindAction(Data, ActionBName);
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();

	const FInputDeviceId HoldDevice = FInputDeviceId::CreateFromInternalId(30);
	const FInputDeviceId ReleaseDevice = FInputDeviceId::CreateFromInternalId(40);

	// Press E on HoldDevice; before threshold is reached, Hold action is Ongoing (not Triggered)
	SendKeyEvent(Data, EKeys::E, IE_Pressed, HoldDevice);
	InputIsTicked(Data, 0.05f);
	TestFalse(TEXT("Hold action not yet triggered"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Hold has a source before the threshold"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {HoldDevice, EInputActionPointerType::None}));

	// Advance time past threshold with no new InputKey event
	InputIsTicked(Data, 0.1f);
	TestTrue(TEXT("Hold action triggered"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Hold keeps its source when triggered"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {HoldDevice, EInputActionPointerType::None}));

	// Press Q on ReleaseDevice (Ongoing, not Triggered yet)
	SendKeyEvent(Data, EKeys::Q, IE_Pressed, ReleaseDevice);
	InputIsTicked(Data, TickDelta);
	TestFalse(TEXT("Release action not triggered on press"), FInputTestHelper::TestTriggered(Data, ActionBName));
	TestTrue(TEXT("Release trigger tracks the press"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionB), {ReleaseDevice, EInputActionPointerType::None}));

	// Release Q on ReleaseDevice -> Triggers
	SendKeyEvent(Data, EKeys::Q, IE_Released, ReleaseDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Release action triggered on release"), FInputTestHelper::TestTriggered(Data, ActionBName));
	TestTrue(TEXT("Release trigger keeps its source"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionB), {ReleaseDevice, EInputActionPointerType::None}));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingDeadzoneAndAnyKeyTest, "Input.ActionDeviceTracking.DeadzoneAndAnyKey", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingDeadzoneAndAnyKeyTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UWorld* World = AnEmptyWorld();
	UControllablePlayer& Data = AControllablePlayer(World);
	TestTrue(TEXT("Controllable Player is valid"), Data.IsValid());

	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Axis1D);
	AnInputAction(Data, ActionBName, EInputActionValueType::Boolean);

	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Gamepad_LeftX);
	UInputModifierDeadZone* DeadZone = NewObject<UInputModifierDeadZone>();
	DeadZone->LowerThreshold = 0.2f;
	AModifierIsAppliedToAnActionMapping(Data, DeadZone, ContextName, ActionAName, EKeys::Gamepad_LeftX);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::D);

	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::AnyKey);

	const UInputAction* ActionA = FInputTestHelper::FindAction(Data, ActionAName);
	const UInputAction* ActionB = FInputTestHelper::FindAction(Data, ActionBName);
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();

	const FInputDeviceId KeyboardDevice = FInputDeviceId::CreateFromInternalId(50);
	const FInputDeviceId GamepadDevice = FInputDeviceId::CreateFromInternalId(60);

	// Stick drift below deadzone on GamepadDevice while KeyboardDevice presses D
	SendAnalogEvent(Data, EKeys::Gamepad_LeftX, 0.05f, GamepadDevice);
	SendKeyEvent(Data, EKeys::D, IE_Pressed, KeyboardDevice);
	InputIsTicked(Data, TickDelta);

	TestTrue(TEXT("ActionA triggered by keyboard"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Deadzoned stick leaves only the keyboard"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {KeyboardDevice, EInputActionPointerType::None}));

	// AnyKey mapping resolves the concrete key's device ID
	TestTrue(TEXT("AnyKey action triggered"), FInputTestHelper::TestTriggered(Data, ActionBName));
	TestTrue(TEXT("AnyKey resolves the keyboard source"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionB), {KeyboardDevice, EInputActionPointerType::None}));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingPointerInputTest, "Input.ActionDeviceTracking.PointerInput", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingPointerInputTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	FScopedInputConsoleVariable CorrectTouch(TEXT("EnhancedInput.CorrectTouchBoolActionKeys"), 1);
	UWorld* World = AnEmptyWorld();
	UControllablePlayer& Data = AControllablePlayer(World);
	TestTrue(TEXT("Controllable Player is valid"), Data.IsValid());

	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Enter);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::LeftMouseButton);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::TouchKeys[0]);

	const UInputAction* ActionA = FInputTestHelper::FindAction(Data, ActionAName);
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();

	// On Windows, keyboard and mouse share the same FInputDeviceId
	const FInputDeviceId SharedKBMDevice = FInputDeviceId::CreateFromInternalId(0);
	const FInputDeviceId TouchDevice = FInputDeviceId::CreateFromInternalId(70);

	// Press Enter -> keyboard routing (not pointer)
	SendKeyEvent(Data, EKeys::Enter, IE_Pressed, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Enter routes to focus"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {SharedKBMDevice, EInputActionPointerType::None}));

	SendKeyEvent(Data, EKeys::Enter, IE_Released, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);

	// Click LeftMouseButton on the same DeviceId -> pointer routing
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Mouse reports Mouse on the keyboard device ID"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {SharedKBMDevice, EInputActionPointerType::Mouse}));

	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Released, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Mouse release retains pointer routing"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {SharedKBMDevice, EInputActionPointerType::Mouse}));

	// Idle tick clears per-tick active state
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Idle tick clears sources"), PlayerInput->GetActiveInputSourcesForAction(ActionA).IsEmpty());

	// Real touches bypass InputKey.
	const FTouchId Touch(TouchDevice, ETouchIndex::Touch1);
	const FVector2D Location(100.f, 200.f);
	PlayerInput->InputTouch(Touch, ETouchType::Began, Location, 1.f, 0);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Native touch reports Touch"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {TouchDevice, EInputActionPointerType::Touch}));
	PlayerInput->InputTouch(Touch, ETouchType::Ended, Location, 0.f, 0);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Touch completed"), FInputTestHelper::TestCompleted(Data, ActionAName));
	TestTrue(TEXT("Touch release retains its source"), PlayerInput->GetActiveInputSourcesForAction(ActionA).Contains(FInputActionSource{TouchDevice, EInputActionPointerType::Touch}));

	SendKeyEvent(Data, EKeys::Enter, IE_Pressed, SharedKBMDevice);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	const auto Sources = PlayerInput->GetActiveInputSourcesForAction(ActionA);
	TestEqual(TEXT("Two routing kinds on one device"), Sources.Num(), 2);
	TestTrue(TEXT("Mouse source"), Sources.Contains(FInputActionSource{SharedKBMDevice, EInputActionPointerType::Mouse}));
	TestTrue(TEXT("Keyboard source"), Sources.Contains(FInputActionSource{SharedKBMDevice, EInputActionPointerType::None}));
	TestTrue(TEXT("Last press was the mouse"), !Sources.IsEmpty() && Sources[0].PointerType == EInputActionPointerType::Mouse);

	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Released, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Keyboard still triggers"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Released mouse leaves only the keyboard"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(ActionA), {SharedKBMDevice, EInputActionPointerType::None}));

	SendKeyEvent(Data, EKeys::Enter, IE_Released, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, SharedKBMDevice);
	SendKeyEvent(Data, EKeys::Enter, IE_Pressed, SharedKBMDevice);
	InputIsTicked(Data, TickDelta);
	const auto KeyboardLast = PlayerInput->GetActiveInputSourcesForAction(ActionA);
	TestTrue(TEXT("Reversing the presses changes routing on the same ID"), KeyboardLast.Num() == 2 && KeyboardLast[0].PointerType == EInputActionPointerType::None);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingTouchMouseTest, "Input.ActionDeviceTracking.TouchAndMouse", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingTouchMouseTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	FScopedInputConsoleVariable CorrectTouch(TEXT("EnhancedInput.CorrectTouchBoolActionKeys"), 1);
	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();
	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::LeftMouseButton);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::TouchKeys[0]);
	const UInputAction* Action = FInputTestHelper::FindAction(Data, ActionAName);
	const FInputDeviceId Device = FInputDeviceId::CreateFromInternalId(0);
	const FInputActionSource TouchSource{Device, EInputActionPointerType::Touch};
	const FInputActionSource MouseSource{Device, EInputActionPointerType::Mouse};

	// Some platforms forward a touch through the mouse-button path.
	PlayerInput->InputKey(FInputKeyEventArgs(nullptr, Device, EKeys::LeftMouseButton, IE_Pressed, 1.f, /*bInIsTouchEvent=*/true, 0));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Touch flag takes precedence over the mouse key"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), TouchSource));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Held touch retains its type"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), TouchSource));
	PlayerInput->InputKey(FInputKeyEventArgs(nullptr, Device, EKeys::LeftMouseButton, IE_Released, 0.f, /*bInIsTouchEvent=*/true, 0));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Completion retains touch routing"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), TouchSource));

	// A shared ID must not collapse simultaneous native touch and mouse input.
	const FTouchId Touch(Device, ETouchIndex::Touch1);
	const FVector2D Location(100.f, 200.f);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, Device);
	PlayerInput->InputTouch(Touch, ETouchType::Began, Location, 1.f, 0);
	InputIsTicked(Data, TickDelta);
	const auto Sources = PlayerInput->GetActiveInputSourcesForAction(Action);
	TestTrue(TEXT("Latest touch comes first"), Sources.Num() == 2 && Sources[0] == TouchSource);
	TestTrue(TEXT("Mouse remains a separate source"), Sources.Contains(MouseSource));

	PlayerInput->InputTouch(Touch, ETouchType::Ended, Location, 0.f, 0);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Only the mouse remains after touch ends"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), MouseSource));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingMappingTest, "Input.ActionDeviceTracking.MappingTriggers", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingMappingTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();
	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::LeftMouseButton);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Gamepad_FaceButton_Bottom);
	UInputTriggerHold* Hold = NewObject<UInputTriggerHold>();
	Hold->HoldTimeThreshold = 0.1f;
	ATriggerIsAppliedToAnActionMapping(Data, Hold, ContextName, ActionAName, EKeys::LeftMouseButton);
	ATriggerIsAppliedToAnActionMapping(Data, NewObject<UInputTriggerPressed>(), ContextName, ActionAName, EKeys::Gamepad_FaceButton_Bottom);

	const UInputAction* Action = FInputTestHelper::FindAction(Data, ActionAName);
	const FInputDeviceId Mouse = FInputDeviceId::CreateFromInternalId(1);
	const FInputDeviceId Pad = FInputDeviceId::CreateFromInternalId(2);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, Mouse);
	InputIsTicked(Data, TickDelta);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Released, Mouse);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Early release cancels mapping hold"), FInputTestHelper::TestCanceled(Data, ActionAName));
	TestTrue(TEXT("Canceled carries pointer source"), PlayerInput->GetActiveInputSourcesForAction(Action).Contains(FInputActionSource{Mouse, EInputActionPointerType::Mouse}));

	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Pressed, Pad);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, Mouse);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Gamepad triggers during mouse hold"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Ongoing mouse hold excluded from gamepad event"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), {Pad, EInputActionPointerType::None}));

	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Released, Pad);
	InputIsTicked(Data, 0.15f);
	TestTrue(TEXT("Hold reaches threshold"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Mouse takes over when triggered"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), {Mouse, EInputActionPointerType::Mouse}));
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Released, Mouse);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Mapping hold completed"), FInputTestHelper::TestCompleted(Data, ActionAName));
	TestTrue(TEXT("Completed carries pointer source"), PlayerInput->GetActiveInputSourcesForAction(Action).Contains(FInputActionSource{Mouse, EInputActionPointerType::Mouse}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingRepeatedTapTest, "Input.ActionDeviceTracking.RepeatedTap", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingRepeatedTapTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::LeftMouseButton);
	UInputTriggerRepeatedTap* Tap = NewObject<UInputTriggerRepeatedTap>();
	Tap->RepeatDelay = 60.0;
	Tap->NumberOfTapsWhichTriggerRepeat = 2;
	ATriggerIsAppliedToAnActionMapping(Data, Tap, ContextName, ActionAName, EKeys::LeftMouseButton);
	const UInputAction* Action = FInputTestHelper::FindAction(Data, ActionAName);
	const FInputActionSource Mouse{FInputDeviceId::CreateFromInternalId(1), EInputActionPointerType::Mouse};

	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Pressed, Mouse.DeviceId);
	InputIsTicked(Data, TickDelta);
	SendKeyEvent(Data, EKeys::LeftMouseButton, IE_Released, Mouse.DeviceId);
	InputIsTicked(Data, TickDelta);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Between taps the mapping is ongoing"), FInputTestHelper::TestOngoing(Data, ActionAName));
	TestTrue(TEXT("Ongoing retains the first tap's source"), HasOnlySource(Data.PlayerInput->GetActiveInputSourcesForAction(Action), Mouse));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingMotionTest, "Input.ActionDeviceTracking.MotionAndGestures", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingMotionTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	FScopedInputConsoleVariable CorrectTouch(TEXT("EnhancedInput.CorrectTouchBoolActionKeys"), 1);
	UPlayerInput* Input = Data.PlayerInput.Get();
	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Axis3D);
	AnInputAction(Data, ActionBName, EInputActionValueType::Axis2D);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Tilt);
	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::Gesture_Pan);
	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::Gesture_Rotate);
	const FName PinchDownName(TEXT("DeviceTrackingPinchDown"));
	AnInputAction(Data, PinchDownName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, PinchDownName, EKeys::Gesture_Pinch);
	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::Gesture_Pinch);
	const UInputAction* Motion = FInputTestHelper::FindAction(Data, ActionAName);
	const UInputAction* Gesture = FInputTestHelper::FindAction(Data, ActionBName);
	const FInputActionSource First{FInputDeviceId::CreateFromInternalId(11), EInputActionPointerType::None};
	const FInputActionSource Second{FInputDeviceId::CreateFromInternalId(12), EInputActionPointerType::None};
	const FVector Zero = FVector::ZeroVector;

	Input->InputMotion(First.DeviceId, FVector(0, 0, 1), Zero, Zero, Zero, 0);
	Input->InputMotion(Second.DeviceId, Zero, Zero, Zero, Zero, 0);
	Input->InputGesture(FInputKeyEventArgs(Second.DeviceId, EKeys::Gesture_Pan, IE_Pressed, FVector2D(0, 1), 0));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Tilt triggers"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Only the nonzero tilt contributes"), HasOnlySource(Data.PlayerInput->GetActiveInputSourcesForAction(Motion), First));
	TestTrue(TEXT("Pan triggers"), FInputTestHelper::TestTriggered(Data, ActionBName));
	TestTrue(TEXT("A vertical pan retains its device"), HasOnlySource(Data.PlayerInput->GetActiveInputSourcesForAction(Gesture), Second));

	Input->InputMotion(First.DeviceId, FVector(1, 0, 0), Zero, Zero, Zero, 0);
	Input->InputMotion(Second.DeviceId, FVector(0, 1, 0), Zero, Zero, Zero, 0);
	Input->InputGesture(FInputKeyEventArgs(Second.DeviceId, EKeys::Gesture_Pan, IE_Released, FVector2D::ZeroVector, 0));
	Input->InputGesture(First.DeviceId, EKeys::Gesture_Rotate, IE_Pressed, 0.5f, 0);
	InputIsTicked(Data, TickDelta);
	const auto Both = Data.PlayerInput->GetActiveInputSourcesForAction(Motion);
	TestTrue(TEXT("Accumulated tilt reports both devices, newest first"), Both.Num() == 2 && Both[0] == Second && Both[1] == First);
	TestTrue(TEXT("Scalar gesture replaces the released pan"), HasOnlySource(Data.PlayerInput->GetActiveInputSourcesForAction(Gesture), First));

	Input->InputGesture(First.DeviceId, EKeys::Gesture_Rotate, IE_Released, 0.f, 0);
	Data.Player->InputGesture(First.DeviceId, EGestureEvent::Magnify, EGesturePhase::Started, FVector2D::ZeroVector, false, 0);
	InputIsTicked(Data, TickDelta);
	const UInputAction* PinchDown = FInputTestHelper::FindAction(Data, PinchDownName);
	TestTrue(TEXT("A zero-delta pinch start triggers the Boolean action"), FInputTestHelper::TestTriggered(Data, PinchDownName));
	TestTrue(TEXT("The pinch start identifies its device"), HasOnlySource(Data.PlayerInput->GetActiveInputSourcesForAction(PinchDown), First));

	Data.Player->InputGesture(First.DeviceId, EGestureEvent::Magnify, EGesturePhase::Update, FVector2D(0.25, 0), false, 0);
	Data.Player->InputGesture(Second.DeviceId, EGestureEvent::Magnify, EGesturePhase::Update, FVector2D(0.5, 0), false, 0);
	InputIsTicked(Data, TickDelta);
	const auto Pinch = Data.PlayerInput->GetActiveInputSourcesForAction(Gesture);
	TestTrue(TEXT("Pinch deltas accumulate from both devices"), Pinch.Num() == 2 && Pinch[0] == Second && Pinch[1] == First);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingOrderTest, "Input.ActionDeviceTracking.EventOrder", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();
	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Enter);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Gamepad_FaceButton_Bottom);
	const UInputAction* Action = FInputTestHelper::FindAction(Data, ActionAName);
	const FInputDeviceId Keyboard = FInputDeviceId::CreateFromInternalId(1);
	const FInputDeviceId PadA = FInputDeviceId::CreateFromInternalId(2);
	const FInputDeviceId PadB = FInputDeviceId::CreateFromInternalId(3);

	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Pressed, PadA);
	SendKeyEvent(Data, EKeys::Enter, IE_Pressed, Keyboard);
	InputIsTicked(Data, TickDelta);
	const auto Pressed = PlayerInput->GetActiveInputSourcesForAction(Action);
	TestTrue(TEXT("Newest press wins regardless of mapping order"), Pressed.Num() == 2 && Pressed[0].DeviceId == Keyboard);
	InputIsTicked(Data, TickDelta);
	const auto Held = PlayerInput->GetActiveInputSourcesForAction(Action);
	TestTrue(TEXT("Order survives a tick without events"), Held.Num() == 2 && Held[0].DeviceId == Keyboard);
	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Pressed, PadB);
	InputIsTicked(Data, TickDelta);
	const auto Combined = PlayerInput->GetActiveInputSourcesForAction(Action);
	TestEqual(TEXT("Two pads sharing a button and one keyboard"), Combined.Num(), 3);
	TestTrue(TEXT("Newest pad wins over held inputs"), !Combined.IsEmpty() && Combined[0].DeviceId == PadB);
	TestTrue(TEXT("First pad still contributes"), Combined.Contains(FInputActionSource{PadA, EInputActionPointerType::None}));
	TestTrue(TEXT("Keyboard still contributes"), Combined.Contains(FInputActionSource{Keyboard, EInputActionPointerType::None}));

	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Released, PadA);
	InputIsTicked(Data, TickDelta);
	// PlayerInput releases the shared key for both pads. Only Enter still contributes to this tick's action.
	TestTrue(TEXT("The keyboard keeps the action triggered"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Only the keyboard drives the release tick"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), {Keyboard, EInputActionPointerType::None}));

	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Pressed, PadA);
	InputIsTicked(Data, TickDelta);
	const auto Repressed = PlayerInput->GetActiveInputSourcesForAction(Action);
	TestTrue(TEXT("Re-press restores both pads alongside the keyboard"), Repressed.Num() == 3 && Repressed[0].DeviceId == PadA);
	TestTrue(TEXT("Releasing one pad preserves the other pad's press"), Repressed.Contains(FInputActionSource{PadB, EInputActionPointerType::None}));

	// An unmatched release can share a batch with the press that produced a pulse.
	FScopedInputConsoleVariable DetectTaps(TEXT("EnhancedInput.DetectSubTickTapsForNonAxisInputs"), 1);
	SendKeyEvent(Data, EKeys::Enter, IE_Released, Keyboard);
	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Released, PadB);
	SendKeyEvent(Data, EKeys::Gamepad_FaceButton_Bottom, IE_Released, PadA);
	InputIsTicked(Data, TickDelta);
	SendKeyEvent(Data, EKeys::Enter, IE_Pressed, Keyboard);
	SendKeyEvent(Data, EKeys::Enter, IE_Released, PadA);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Unrelated release cannot steal a press"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Action), {Keyboard, EInputActionPointerType::None}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionDeviceTrackingPairedTest, "Input.ActionDeviceTracking.PairedAxes", UE::EnhancedInput::ActionDeviceTrackingTest::TestFlags)

bool FInputActionDeviceTrackingPairedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionDeviceTrackingTest;

	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	UEnhancedPlayerInput* PlayerInput = Data.PlayerInput.Get();
	AnInputContextIsAppliedToAPlayer(Data, ContextName, 0);
	AnInputAction(Data, ActionAName, EInputActionValueType::Axis2D);
	AnInputAction(Data, ActionBName, EInputActionValueType::Axis2D);
	AnActionIsMappedToAKey(Data, ContextName, ActionAName, EKeys::Gamepad_Left2D);
	AnActionIsMappedToAKey(Data, ContextName, ActionBName, EKeys::Mouse2D);
	const UInputAction* Stick = FInputTestHelper::FindAction(Data, ActionAName);
	const UInputAction* Mouse = FInputTestHelper::FindAction(Data, ActionBName);
	const FInputDeviceId PadDevice = FInputDeviceId::CreateFromInternalId(1);
	const FInputDeviceId MouseDevice = FInputDeviceId::CreateFromInternalId(2);
	SendAnalogEvent(Data, EKeys::Gamepad_LeftY, 0.8f, PadDevice);
	SendAnalogEvent(Data, EKeys::Gamepad_LeftY, 0.f, MouseDevice);
	SendAnalogEvent(Data, EKeys::MouseX, 4.f, MouseDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Paired stick ignores zero samples from other devices"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Stick), {PadDevice, EInputActionPointerType::None}));
	TestTrue(TEXT("Mouse2D inherits X device and pointer routing"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Mouse), {MouseDevice, EInputActionPointerType::Mouse}));

	SendAnalogEvent(Data, EKeys::Gamepad_LeftY, 0.f, PadDevice);
	InputIsTicked(Data, TickDelta);
	ATriggerIsAppliedToAnActionMapping(Data, NewObject<UInputTriggerReleased>(), ContextName, ActionAName, EKeys::Gamepad_Left2D);
	const FInputDeviceId OtherPad = FInputDeviceId::CreateFromInternalId(3);
	SendAnalogEvent(Data, EKeys::Gamepad_LeftX, 1.f, OtherPad);
	InputIsTicked(Data, TickDelta);
	SendAnalogEvent(Data, EKeys::Gamepad_LeftX, 0.f, OtherPad);
	SendAnalogEvent(Data, EKeys::Gamepad_LeftX, 0.f, PadDevice);
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("Returning to center triggers Released"), FInputTestHelper::TestTriggered(Data, ActionAName));
	TestTrue(TEXT("Idle pad cannot steal the paired release"), HasOnlySource(PlayerInput->GetActiveInputSourcesForAction(Stick), {OtherPad, EInputActionPointerType::None}));
	return true;
}
