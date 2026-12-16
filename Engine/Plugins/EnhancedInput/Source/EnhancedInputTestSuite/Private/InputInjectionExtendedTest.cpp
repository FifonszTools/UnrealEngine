// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Engine.h"
#include "Engine/LocalPlayer.h"
#include "EnhancedPlayerInput.h"
#include "GameFramework/PlayerController.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "HAL/PlatformTime.h"
#include "InputAction.h"
#include "InputMappingContext.h"
#include "InputModifiers.h"
#include "InputTestFramework.h"
#include "InputTriggers.h"
#include "Misc/AutomationTest.h"
#include "UserSettings/EnhancedInputUserSettings.h"

// Tests for input injection (one-shot, continuous, forced and by player mapping name), and for raw key and gesture
// samples as Enhanced Input sees them.

constexpr auto InjectionTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter;
constexpr auto InjectionKnownBugTestFlags = InjectionTestFlags | InputKnownBugTestFlags;

// The listeners are bound through a key mapping, so every action gets one on a key that the tests never press.
static UControllablePlayer& InjectionTest_APlayerWithAction(FAutomationTestBase* Test, EInputActionValueType ValueType)
{
	UWorld* World =
	GIVEN(AnEmptyWorld());

	UControllablePlayer& Data =
	AND(AControllablePlayer(World));
	Test->TestTrue(TEXT("Controllable Player is valid"), Data.IsValid());

	AND(AnInputContextIsAppliedToAPlayer(Data, TestContext, 0));
	AND(AnInputAction(Data, TestAction, ValueType));
	AND(AnActionIsMappedToAKey(Data, TestContext, TestAction, TestKey4));
	return Data;
}

// The mocked subsystem is not registered with the Enhanced Input module and is not the player input's owning
// subsystem, so neither the module tick nor ProcessInputStack applies continuous and forced input. Apply it
// explicitly before each tick, as production does at consume time.
static void InjectionTest_TickWithForcedInput(UControllablePlayer& Data, float Delta)
{
	FInputTestHelper::TickForcedInput(Data, Delta);
	InputIsTicked(Data, Delta);
}

static float InjectionTest_GetActionValue(UControllablePlayer& Data, FName ActionName)
{
	return Data.PlayerInput->GetActionValue(FInputTestHelper::FindAction(Data, ActionName)).Get<float>();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionNotReinjectedReleasesTest, "Input.Injection.NotReinjectedReleasesNextTick", InjectionTestFlags)

bool FInputInjectionNotReinjectedReleasesTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));

	WHEN(AnInputIsInjected(Data, TestAction, FInputActionValue(0.5f)));
	AND(InputIsTicked(Data));
	THEN(PressingKeyTriggersAction(Data, TestAction));
	TestEqual(TEXT("Injected value"), FInputTestHelper::GetTriggered<float>(Data, TestAction), 0.5f);

	WHEN(InputIsTicked(Data));
	THEN(ReleasingKeyTriggersCompleted(Data, TestAction));
	ANDALSO(!FInputTestHelper::TestTriggered(Data, TestAction));
	TestEqual(TEXT("Value after the injection stops"), InjectionTest_GetActionValue(Data, TestAction), 0.f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionModifiersApplyTest, "Input.Injection.ModifiersApplyToInjectedValue", InjectionTestFlags)

bool FInputInjectionModifiersApplyTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));

	UInputModifierScalar* Scalar = NewObject<UInputModifierScalar>();
	Scalar->Scalar = FVector(2.0);
	AND(AModifierIsAppliedToAnAction(Data, Scalar, TestAction));

	// Injection modifiers act like mapping modifiers and run before the action modifiers.
	const TArray<UInputModifier*> InjectionModifiers = { NewObject<UInputModifierNegate>() };
	WHEN(Data.Subsystem->InjectInputForAction(FInputTestHelper::FindAction(Data, TestAction), FInputActionValue(0.5f), InjectionModifiers, TArray<UInputTrigger*>()));
	AND(InputIsTicked(Data));
	TestEqual(TEXT("Injection modifier then action modifier"), InjectionTest_GetActionValue(Data, TestAction), -1.f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionContinuousTriggerStateTest, "Input.Injection.ContinuousTriggerStateAccumulates", InjectionTestFlags)

bool FInputInjectionContinuousTriggerStateTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));

	UInputTriggerHold* Hold = NewObject<UInputTriggerHold>();
	Hold->HoldTimeThreshold = 0.5f;
	const TArray<UInputTrigger*> Triggers = { Hold };
	WHEN(Data.Subsystem->StartContinuousInputInjectionForAction(FInputTestHelper::FindAction(Data, TestAction), FInputActionValue(1.f), TArray<UInputModifier*>(), Triggers));

	// The injection owns copies of the triggers, so changing the caller's object afterwards has no effect.
	Hold->HoldTimeThreshold = 100.f;

	for (int32 TickIndex = 0; TickIndex < 3; ++TickIndex)
	{
		InjectionTest_TickWithForcedInput(Data, 0.125f);
		TestFalse(*FString::Printf(TEXT("Hold has not triggered after %d ticks"), TickIndex + 1), FInputTestHelper::TestTriggered(Data, TestAction));
	}

	WHEN(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(HoldingKeyTriggersAction(Data, TestAction));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionUpdatePreservesTriggerStateTest, "Input.Injection.UpdatePreservesTriggerState", InjectionTestFlags)

bool FInputInjectionUpdatePreservesTriggerStateTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));
	UInputAction* Action = FInputTestHelper::FindAction(Data, TestAction);

	UInputTriggerHold* Hold = NewObject<UInputTriggerHold>();
	Hold->HoldTimeThreshold = 0.5f;
	const TArray<UInputTrigger*> Triggers = { Hold };
	WHEN(Data.Subsystem->StartContinuousInputInjectionForAction(Action, FInputActionValue(1.f), TArray<UInputModifier*>(), Triggers));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));

	WHEN(Data.Subsystem->UpdateValueOfContinuousInputInjectionForAction(Action, FInputActionValue(0.8f)));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(!FInputTestHelper::TestTriggered(Data, TestAction));

	WHEN(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(HoldingKeyTriggersAction(Data, TestAction));
	TestEqual(TEXT("The updated value is reported"), FInputTestHelper::GetTriggered<float>(Data, TestAction), 0.8f);

	WHEN(Data.Subsystem->StopContinuousInputInjectionForAction(Action));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(ReleasingKeyTriggersCompleted(Data, TestAction));
	ANDALSO(!Data.Subsystem->HasContinuousInputInjectionForAction(Action));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionSameTickMergeTest, "Input.Injection.SameTickInjectionsMergeByMagnitude", InjectionTestFlags)

bool FInputInjectionSameTickMergeTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));
	UInputAction* CumulativeAction =
	AND(AnInputAction(Data, TestAction2, EInputActionValueType::Axis1D));
	CumulativeAction->AccumulationBehavior = EInputActionAccumulationBehavior::Cumulative;

	WHEN(AnInputIsInjected(Data, TestAction, FInputActionValue(0.3f)));
	AND(AnInputIsInjected(Data, TestAction, FInputActionValue(-0.8f)));
	AND(AnInputIsInjected(Data, TestAction2, FInputActionValue(0.3f)));
	AND(AnInputIsInjected(Data, TestAction2, FInputActionValue(-0.8f)));
	AND(InputIsTicked(Data));

	TestEqual(TEXT("Highest magnitude wins by default"), InjectionTest_GetActionValue(Data, TestAction), -0.8f, KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Cumulative actions sum the injections"), InjectionTest_GetActionValue(Data, TestAction2), -0.5f, KINDA_SMALL_NUMBER);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionUpdateWithoutStartTest, "Input.Injection.UpdateWithoutStartDoesNotInject", InjectionKnownBugTestFlags)

bool FInputInjectionUpdateWithoutStartTest::RunTest(const FString& Parameters)
{
	// Known bug: UpdateValueOfContinuousInputInjectionForAction uses FindOrAdd, so an update without a start
	// silently starts an injection that runs until it is stopped.
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));
	UInputAction* Action = FInputTestHelper::FindAction(Data, TestAction);

	WHEN(Data.Subsystem->UpdateValueOfContinuousInputInjectionForAction(Action, FInputActionValue(1.f)));
	THEN(!Data.Subsystem->HasContinuousInputInjectionForAction(Action));

	WHEN(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(FInputTestHelper::TestNoTrigger(Data, TestAction));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionForPlayerMappingTest, "Input.Injection.ForPlayerMappingResolvesAction", InjectionTestFlags)

bool FInputInjectionForPlayerMappingTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));
	TestTrue(TEXT("Registered the context with the user settings"), Data.UserSettings->RegisterInputMappingContext(FInputTestHelper::FindContext(Data, TestContext)));

	// The test action's player mappable key name is the action name.
	WHEN(Data.Subsystem->InjectInputForPlayerMapping(TestAction, FInputActionValue(0.5f), TArray<UInputModifier*>(), TArray<UInputTrigger*>()));
	AND(InputIsTicked(Data));
	TestEqual(TEXT("One-shot injection by mapping name"), InjectionTest_GetActionValue(Data, TestAction), 0.5f);

	WHEN(Data.Subsystem->StartContinuousInputInjectionForPlayerMapping(TestAction, FInputActionValue(0.25f), TArray<UInputModifier*>(), TArray<UInputTrigger*>()));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	TestEqual(TEXT("Continuous injection by mapping name"), InjectionTest_GetActionValue(Data, TestAction), 0.25f);

	WHEN(Data.Subsystem->StopContinuousInputInjectionForPlayerMapping(TestAction));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	TestEqual(TEXT("Stopped by mapping name"), InjectionTest_GetActionValue(Data, TestAction), 0.f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionUnknownPlayerMappingTest, "Input.Injection.UnknownPlayerMappingDoesNotMutateProfile", InjectionKnownBugTestFlags)

bool FInputInjectionUnknownPlayerMappingTest::RunTest(const FString& Parameters)
{
	// Known bug: the const FindMappingsInRow adds an empty row for an unknown mapping name, so every lookup with a
	// wrong name leaves a row behind in the active key profile (and in the save).
	AddExpectedMessagePlain(TEXT("Could not find a Input Action for mapping name"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));
	Data.UserSettings->RegisterInputMappingContext(FInputTestHelper::FindContext(Data, TestContext));

	const UEnhancedPlayerMappableKeyProfile* Profile = Data.UserSettings->GetActiveKeyProfile();
	if (!TestNotNull(TEXT("Active key profile"), Profile))
	{
		return false;
	}
	const int32 NumRowsBefore = Profile->GetPlayerMappingRows().Num();

	WHEN(Data.Subsystem->InjectInputForPlayerMapping(TEXT("NoSuchMapping"), FInputActionValue(0.5f), TArray<UInputModifier*>(), TArray<UInputTrigger*>()));
	TestEqual(TEXT("A lookup with an unknown name adds no row"), Profile->GetPlayerMappingRows().Num(), NumRowsBefore);
	TestNull(TEXT("No row exists for the unknown name"), Profile->FindKeyMappingRow(TEXT("NoSuchMapping")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionForcedActionTest, "Input.Injection.ForcedActionAppliesUntilRemoved", InjectionTestFlags)

bool FInputInjectionForcedActionTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));

	WHEN(FInputTestHelper::ApplyForcedActionInput(Data, TestAction, FInputActionValue(0.75f)));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(PressingKeyTriggersAction(Data, TestAction));
	TestEqual(TEXT("Forced value"), InjectionTest_GetActionValue(Data, TestAction), 0.75f);

	WHEN(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(HoldingKeyTriggersAction(Data, TestAction));

	WHEN(FInputTestHelper::RemoveForcedActionInput(Data, TestAction));
	AND(InjectionTest_TickWithForcedInput(Data, 0.125f));
	THEN(ReleasingKeyTriggersCompleted(Data, TestAction));
	TestEqual(TEXT("Value after removal"), InjectionTest_GetActionValue(Data, TestAction), 0.f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionVectorUsesActionTypeTest, "Input.Injection.VectorUsesActionValueType", InjectionTestFlags)

bool FInputInjectionVectorUsesActionTypeTest::RunTest(const FString& Parameters)
{
	UControllablePlayer& Data =
	GIVEN(InjectionTest_APlayerWithAction(this, EInputActionValueType::Axis1D));

	WHEN(Data.Subsystem->InjectInputVectorForAction(FInputTestHelper::FindAction(Data, TestAction), FVector(1.0, 2.0, 3.0), TArray<UInputModifier*>(), TArray<UInputTrigger*>()));
	AND(InputIsTicked(Data));
	TestEqual(TEXT("Y and Z are dropped for an Axis1D action"), FInputTestHelper::GetActionData(Data, TestAction).GetValue().Get<FVector>(), FVector(1.0, 0.0, 0.0));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionAbsoluteAnalogSamplesTest, "Input.Injection.AbsoluteAnalogSamplesInOneFrame", InjectionKnownBugTestFlags)

bool FInputInjectionAbsoluteAnalogSamplesTest::RunTest(const FString& Parameters)
{
	// Known bug (UPlayerInput): IE_Axis samples are summed within a frame. That is right for relative axes such as
	// mouse deltas, but a stick reports its absolute position, so two polls in one frame report double the deflection.
	UWorld* World =
	GIVEN(AnEmptyWorld());
	UControllablePlayer& Data =
	AND(AControllablePlayer(World));
	AND(AnInputContextIsAppliedToAPlayer(Data, TestContext, 0));
	AND(AnInputAction(Data, TestAction, EInputActionValueType::Axis1D));
	AND(AnActionIsMappedToAKey(Data, TestContext, TestAction, EKeys::Gamepad_LeftX));

	WHEN(AKeyIsActuated(Data, EKeys::Gamepad_LeftX, 0.5f));
	AND(AKeyIsActuated(Data, EKeys::Gamepad_LeftX, 0.6f));
	AND(InputIsTicked(Data));
	TestEqual(TEXT("The stick reports its latest position"), InjectionTest_GetActionValue(Data, TestAction), 0.6f, KINDA_SMALL_NUMBER);

	return true;
}

static void InjectionTest_APinchSampleArrives(UControllablePlayer& Data, EGesturePhase Phase, double LogSpanDelta)
{
	Data.Player->InputGesture(INPUTDEVICEID_NONE, EGestureEvent::Magnify, Phase, FVector2D(LogSpanDelta, 0.0), false, FPlatformTime::Cycles64());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionGestureRecoversAfterFlushTest, "Input.Injection.GestureRecoversAfterFlush", InjectionTestFlags)

bool FInputInjectionGestureRecoversAfterFlushTest::RunTest(const FString& Parameters)
{
	FScopedInputConsoleVariable CorrectTouch(TEXT("EnhancedInput.CorrectTouchBoolActionKeys"), 1);
	FScopedInputConsoleVariable IgnorePendingPress(TEXT("EnhancedInput.IgnorePressedKeysPendingSwapOnRebuild"), 1);
	FScopedInputConsoleVariable IgnoreHeldKeys(TEXT("EnhancedInput.IgnoreHeldDigitalActionKeysOnFlush"), 1);

	// A mapping ignored during a pinch must recover on release, even if input was flushed.
	const FName LateContext(TEXT("LateGestureContext"));

	UWorld* World =
	GIVEN(AnEmptyWorld());
	UControllablePlayer& Data =
	AND(AControllablePlayer(World));

	// Control: a gesture mapping that exists before the flush.
	AND(AnInputContextIsAppliedToAPlayer(Data, TestContext, 0));
	AND(AnInputAction(Data, TestAction2, EInputActionValueType::Boolean));
	AND(AnActionIsMappedToAKey(Data, TestContext, TestAction2, EKeys::Gesture_Pinch));

	// The gesture mapping under test, added later while a gesture starts.
	AND(AnInputContextIsAppliedToAPlayer(Data, LateContext, 0));
	UInputAction* LateAction =
	AND(AnInputAction(Data, TestAction, EInputActionValueType::Boolean));
	// Non-consuming, so the late context (evaluated first at equal priority) does not hide the key from the control.
	LateAction->bConsumeInput = false;
	AND(AnActionIsMappedToAKey(Data, LateContext, TestAction, EKeys::Gesture_Pinch));
	AND(AnInputContextIsRemovedFromAPlayer(Data, LateContext));
	AND(ControlMappingsAreRebuiltPreservingState(Data));

	WHEN(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Started, 0.0));
	AND(InputIsTicked(Data));
	THEN(PressingKeyTriggersAction(Data, TestAction2));
	AND(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Ended, 0.0));
	AND(InputIsTicked(Data));

	WHEN(Data.PlayerInput->FlushPressedKeys());
	AND(InputIsTicked(Data));

	// The control mapping keeps working after the flush.
	WHEN(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Started, 0.0));
	AND(InputIsTicked(Data));
	TestTrue(TEXT("The control triggers on the first gesture after the flush"), FInputTestHelper::TestTriggered(Data, TestAction2));
	AND(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Ended, 0.0));
	AND(InputIsTicked(Data));
	TestTrue(TEXT("The control completes when the gesture ends"), FInputTestHelper::TestCompleted(Data, TestAction2));
	AND(InputIsTicked(Data));

	// A gesture starts in the same frame that the late context is added, so the new mapping is ignored until release.
	WHEN(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Started, 0.0));
	{
		FModifyContextOptions Options;
		Options.bForceImmediately = true;
		Data.Subsystem->AddMappingContext(FInputTestHelper::FindContext(Data, LateContext), 0, Options);
	}
	AND(InputIsTicked(Data));
	TestTrue(TEXT("The control triggers while the late mapping is ignored"), FInputTestHelper::TestTriggered(Data, TestAction2));
	TestTrue(TEXT("The late mapping is ignored while its gesture is held"), FInputTestHelper::TestNoTrigger(Data, TestAction));

	// A local player sends a simulated key release during the flush while the actual pinch is still held.
	Data.Player->Player = NewObject<ULocalPlayer>(GEngine);
	Data.Player->Player->PlayerController = Data.Player;
	WHEN(Data.PlayerInput->FlushPressedKeys());
	TestTrue(TEXT("The late mapping remains ignored across the flush"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, LateAction));
	AND(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Update, 0.25));
	AND(InputIsTicked(Data));
	TestTrue(TEXT("An update cannot clear the ignore"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, LateAction));
	TestTrue(TEXT("The held pinch does not trigger the late mapping"), FInputTestHelper::TestNoTrigger(Data, TestAction));
	AND(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Ended, 0.0));
	AND(InputIsTicked(Data));
	TestFalse(TEXT("Ending the pinch clears the ignore"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, LateAction));

	// A new gesture must reach both mappings.
	WHEN(InjectionTest_APinchSampleArrives(Data, EGesturePhase::Started, 0.0));
	AND(InputIsTicked(Data));
	THEN(PressingKeyTriggersAction(Data, TestAction2));
	ANDALSO(PressingKeyTriggersAction(Data, TestAction));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionGestureEndsBeforeFlushTest, "Input.Injection.GestureEndsBeforeFlush", InjectionTestFlags)

bool FInputInjectionGestureEndsBeforeFlushTest::RunTest(const FString& Parameters)
{
	FScopedInputConsoleVariable CorrectTouch(TEXT("EnhancedInput.CorrectTouchBoolActionKeys"), 1);
	FScopedInputConsoleVariable IgnoreHeldKeys(TEXT("EnhancedInput.IgnoreHeldDigitalActionKeysOnFlush"), 1);
	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	AnInputContextIsAppliedToAPlayer(Data, TestContext, 0);
	UInputAction* Action = AnInputAction(Data, TestAction, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, TestContext, TestAction, EKeys::Gesture_Pinch);
	AnInputContextIsRemovedFromAPlayer(Data, TestContext);
	ControlMappingsAreRebuiltPreservingState(Data);

	InjectionTest_APinchSampleArrives(Data, EGesturePhase::Started, 0.0);
	InjectionTest_APinchSampleArrives(Data, EGesturePhase::Update, 0.25);
	InputIsTicked(Data);
	FModifyContextOptions Options;
	Options.bForceImmediately = true;
	Data.Subsystem->AddMappingContext(FInputTestHelper::FindContext(Data, TestContext), 0, Options);
	TestTrue(TEXT("The new mapping ignores the held pinch"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, Action));

	// Flush with the real end still queued, before the input tick updates bDown.
	Data.Player->Player = NewObject<ULocalPlayer>(GEngine);
	Data.Player->Player->PlayerController = Data.Player;
	InjectionTest_APinchSampleArrives(Data, EGesturePhase::Ended, 0.0);
	Data.PlayerInput->FlushPressedKeys();
	InputIsTicked(Data);
	TestFalse(TEXT("The queued end clears the ignore despite the flush"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, Action));

	InjectionTest_APinchSampleArrives(Data, EGesturePhase::Started, 0.0);
	InjectionTest_APinchSampleArrives(Data, EGesturePhase::Update, 0.25);
	InputIsTicked(Data);
	TestTrue(TEXT("The first pinch after the flush triggers"), FInputTestHelper::TestTriggered(Data, TestAction));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionForcedGestureReleaseTest, "Input.Injection.ForcedGestureRelease", InjectionTestFlags)

bool FInputInjectionForcedGestureReleaseTest::RunTest(const FString& Parameters)
{
	FScopedInputConsoleVariable InjectZero(TEXT("EnhancedInput.InjectZeroValueOnForcedKeyRemoval"), 1);
	FScopedInputConsoleVariable IgnoreHeldKeys(TEXT("EnhancedInput.IgnoreHeldDigitalActionKeysOnFlush"), 1);
	FScopedInputConsoleVariable CorrectTouch(TEXT("EnhancedInput.CorrectTouchBoolActionKeys"), 1);
	UControllablePlayer& Data = AControllablePlayer(AnEmptyWorld());
	AnInputContextIsAppliedToAPlayer(Data, TestContext, 0);
	UInputAction* Action = AnInputAction(Data, TestAction, EInputActionValueType::Boolean);
	AnActionIsMappedToAKey(Data, TestContext, TestAction, EKeys::Gesture_Pinch);
	AnInputContextIsRemovedFromAPlayer(Data, TestContext);
	ControlMappingsAreRebuiltPreservingState(Data);

	// Add the mapping while the forced gesture is already held.
	FInputTestHelper::ApplyForcedInput(Data, EKeys::Gesture_Pinch, FInputActionValue(1.f));
	InjectionTest_TickWithForcedInput(Data, 0.125f);
	FModifyContextOptions Options;
	Options.bForceImmediately = true;
	Data.Subsystem->AddMappingContext(FInputTestHelper::FindContext(Data, TestContext), 0, Options);
	TestTrue(TEXT("The new mapping ignores the held gesture"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, Action));

	// Removing forced input sends a simulated release before it flushes. That release ends the gesture.
	FInputTestHelper::RemoveForcedInput(Data, EKeys::Gesture_Pinch);
	TestFalse(TEXT("Removing the forced gesture clears the ignore"), Data.PlayerInput->IsKeyIgnored(EKeys::Gesture_Pinch, Action));
	InputIsTicked(Data);
	FInputTestHelper::ApplyForcedInput(Data, EKeys::Gesture_Pinch, FInputActionValue(1.f));
	InjectionTest_TickWithForcedInput(Data, 0.125f);
	TestTrue(TEXT("The next forced gesture triggers"), FInputTestHelper::TestTriggered(Data, TestAction));
	FInputTestHelper::RemoveForcedInput(Data, EKeys::Gesture_Pinch);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputInjectionMotionAfterFlushTest, "Input.Injection.MotionRecoversAfterFlush", InjectionTestFlags)

bool FInputInjectionMotionAfterFlushTest::RunTest(const FString& Parameters)
{
	// InputMotion also leaves bWasJustFlushed set, but motion keys are analog: Enhanced Input never ignores them on a
	// flush or rebuild, so the stale flag does not reach Enhanced Input. This guards that.
	UWorld* World =
	GIVEN(AnEmptyWorld());
	UControllablePlayer& Data =
	AND(AControllablePlayer(World));
	AND(AnInputContextIsAppliedToAPlayer(Data, TestContext, 0));
	AND(AnInputAction(Data, TestAction, EInputActionValueType::Axis3D));
	AND(AnActionIsMappedToAKey(Data, TestContext, TestAction, EKeys::Tilt));

	const FVector Tilt(0.25, 0.5, 0.75);
	WHEN(Data.PlayerInput->InputMotion(INPUTDEVICEID_NONE, Tilt, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FPlatformTime::Cycles64()));
	AND(InputIsTicked(Data));
	THEN(PressingKeyTriggersAction(Data, TestAction));

	WHEN(Data.PlayerInput->FlushPressedKeys());
	AND(InputIsTicked(Data));
	AND(Data.PlayerInput->InputMotion(INPUTDEVICEID_NONE, Tilt, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FPlatformTime::Cycles64()));
	AND(InputIsTicked(Data));
	THEN(PressingKeyTriggersAction(Data, TestAction));
	TestEqual(TEXT("Tilt after the flush"), FInputTestHelper::GetTriggered<FVector>(Data, TestAction), Tilt);

	return true;
}
