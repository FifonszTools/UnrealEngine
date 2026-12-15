// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InputActionProcessorTest.h"
#include "EnhancedInputComponent.h"
#include "GameFramework/PlayerInput.h"
#include "InputTestFramework.h"
#include "InputTriggers.h"
#include "Misc/AutomationTest.h"

namespace UE::EnhancedInput::ActionProcessorTest
{
	constexpr auto TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter;
	constexpr float TickDelta = 1.f / 60.f;
	constexpr double HoldTimeStepsPerSecond = 64.0;

	UControllablePlayer& APlayerWithAnAxisAction(FAutomationTestBase& Test)
	{
		UWorld* World = AnEmptyWorld();
		UControllablePlayer& Data = AControllablePlayer(World, UInputTestProcessingPlayerInput::StaticClass());
		Test.TestTrue(TEXT("Controllable Player is valid"), Data.IsValid());
		AnInputContextIsAppliedToAPlayer(Data, TestContext, 0);
		AnInputAction(Data, TestAction, EInputActionValueType::Axis1D);
		// The mapping binds the listeners the checks read; the input itself is injected.
		AnActionIsMappedToAKey(Data, TestContext, TestAction, TestKey);
		return Data;
	}

	float RoundHoldTime(float ElapsedTime)
	{
		return static_cast<float>(FMath::RoundHalfFromZero(static_cast<double>(ElapsedTime) * HoldTimeStepsPerSecond) / HoldTimeStepsPerSecond);
	}

	UInputTestProcessingPlayerInput& ProcessingInput(UControllablePlayer& Data)
	{
		return *CastChecked<UInputTestProcessingPlayerInput>(Data.PlayerInput);
	}

	UInputTestProcessingPlayerInput::FProcessor AHoldTimeProcessor()
	{
		UInputTestProcessingPlayerInput::FProcessor Processor;
		Processor.ProcessElapsedTime = [](const UInputAction&, float ElapsedTime) { return RoundHoldTime(ElapsedTime); };
		return Processor;
	}

	void HoldTheAction(UControllablePlayer& Data, int32 Ticks, float& InOutUnprocessedTime)
	{
		for (int32 Tick = 0; Tick < Ticks; ++Tick)
		{
			AnInputIsInjected(Data, TestAction, FInputActionValue(0.5f));
			InputIsTicked(Data, TickDelta);
			InOutUnprocessedTime += TickDelta;
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputStackEvaluatedTest, "Input.Stack.Evaluated", UE::EnhancedInput::ActionProcessorTest::TestFlags)

bool FInputStackEvaluatedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionProcessorTest;

	UControllablePlayer& Data = APlayerWithAnAxisAction(*this);
	UPlayerInput& Input = ProcessingInput(Data);
	UEnhancedInputComponent* Blocker = NewObject<UEnhancedInputComponent>(Data.InputComponent->GetOuter());
	UEnhancedInputComponent* Top = NewObject<UEnhancedInputComponent>(Data.InputComponent->GetOuter());
	const TArray<UInputComponent*> Stack = { Data.InputComponent.Get(), Blocker, Top };
	int32 Calls = 0;
	TArray<UInputComponent*> Observed;
	const FDelegateHandle Handle = UPlayerInput::OnInputStackEvaluated.AddLambda(
		[&](UPlayerInput& Source, TConstArrayView<UInputComponent*> Evaluated)
		{
			if (&Source == &Input)
			{
				++Calls;
				Observed.Reset();
				Observed.Append(Evaluated);
			}
		});

	Blocker->bBlockInput = true;
	Input.ProcessInputStack(Stack, TickDelta, false);
	TestTrue(TEXT("The evaluated range includes the blocker in stack order"),
		Observed.Num() == 2 && Observed[0] == Blocker && Observed[1] == Top);
	Blocker->bBlockInput = false;
	Input.ProcessInputStack(Stack, TickDelta, false);
	TestTrue(TEXT("A second pass sees the entire stack"), Observed == Stack);
	Input.ProcessInputStack({}, TickDelta, false);
	TestTrue(TEXT("An empty pass clears eligibility"), Observed.IsEmpty());
	TestEqual(TEXT("One notification per pass"), Calls, 3);
	{
		UE::Input::FScopedAllowOffGameThreadInputEvaluation AsyncScope;
		Input.ProcessInputStack(Stack, TickDelta, false);
	}
	UPlayerInput::OnInputStackEvaluated.Remove(Handle);
	TestEqual(TEXT("Async evaluation on the game thread does not notify"), Calls, 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionProcessorValueTest, "Input.ActionProcessor.Value", UE::EnhancedInput::ActionProcessorTest::TestFlags)

bool FInputActionProcessorValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionProcessorTest;

	UControllablePlayer& Data = APlayerWithAnAxisAction(*this);
	UInputTriggerDown* Down = NewObject<UInputTriggerDown>();
	Down->ActuationThreshold = 0.5f;
	ATriggerIsAppliedToAnAction(Data, Down, TestAction);
	const UInputAction* Action = FInputTestHelper::FindAction(Data, TestAction);

	AnInputIsInjected(Data, TestAction, FInputActionValue(0.6f));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("without a processor, 0.6 passes the Down trigger's 0.5 threshold"), FInputTestHelper::TestTriggered(Data, TestAction));

	UInputTestProcessingPlayerInput::FProcessor Processor;
	Processor.ProcessValue = [](const UInputAction&, const FInputActionValue& Value) { return FInputActionValue(Value.GetValueType(), Value.Get<FVector>() - FVector(0.2, 0.0, 0.0)); };
	ProcessingInput(Data).SetProcessor(Action, MoveTemp(Processor));

	AnInputIsInjected(Data, TestAction, FInputActionValue(0.6f));
	InputIsTicked(Data, TickDelta);
	TestFalse(TEXT("the trigger evaluates the processed 0.4, under its threshold"), FInputTestHelper::TestTriggered(Data, TestAction));
	TestEqual(TEXT("the action holds the processed value"), FInputTestHelper::GetActionData(Data, TestAction).GetValue().Get<float>(), 0.4f, UE_KINDA_SMALL_NUMBER);

	AnInputIsInjected(Data, TestAction, FInputActionValue(0.9f));
	InputIsTicked(Data, TickDelta);
	TestTrue(TEXT("0.9 is processed to 0.7 and triggers"), FInputTestHelper::TestTriggered(Data, TestAction));
	TestEqual(TEXT("and the listener receives the processed value"), FInputTestHelper::GetTriggered<float>(Data, TestAction), 0.7f, UE_KINDA_SMALL_NUMBER);

	ProcessingInput(Data).ClearProcessor(Action);
	AnInputIsInjected(Data, TestAction, FInputActionValue(0.9f));
	InputIsTicked(Data, TickDelta);
	TestEqual(TEXT("after ClearProcessor the listener receives the value as evaluated"), FInputTestHelper::GetTriggered<float>(Data, TestAction), 0.9f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputActionProcessorHoldTimeTest, "Input.ActionProcessor.HoldTime", UE::EnhancedInput::ActionProcessorTest::TestFlags)

bool FInputActionProcessorHoldTimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EnhancedInput::ActionProcessorTest;

	UControllablePlayer& Data = APlayerWithAnAxisAction(*this);
	const UInputAction* Action = FInputTestHelper::FindAction(Data, TestAction);
	ProcessingInput(Data).SetProcessor(Action, AHoldTimeProcessor());

	// A 1/60 s frame is 1.07 steps of 1/64 s: rounding the accumulated time each frame would lose 0.07 steps a frame.
	float UnprocessedTime = 0.f;
	HoldTheAction(Data, 91, UnprocessedTime);
	const FInputActionInstance& Held = FInputTestHelper::GetActionData(Data, TestAction);
	TestEqual(TEXT("after 91 frames, off the 1/64 s grid, the hold time is the accumulated time, rounded once"), Held.GetElapsedTime(), RoundHoldTime(UnprocessedTime));
	TestEqual(TEXT("and so is the triggered time"), Held.GetTriggeredTime(), RoundHoldTime(UnprocessedTime));
	TestEqual(TEXT("The evaluation interval is neither accumulated nor rounded"), Held.GetEvaluationDeltaTime(), TickDelta);

	ProcessingInput(Data).ClearProcessor(Action);
	HoldTheAction(Data, 1, UnprocessedTime);
	TestEqual(TEXT("after ClearProcessor the hold time continues from the unprocessed time"), FInputTestHelper::GetActionData(Data, TestAction).GetElapsedTime(), UnprocessedTime);

	ProcessingInput(Data).SetProcessor(Action, AHoldTimeProcessor());
	HoldTheAction(Data, 5, UnprocessedTime);
	ProcessingInput(Data).SetProcessor(Action, UInputTestProcessingPlayerInput::FProcessor());
	HoldTheAction(Data, 1, UnprocessedTime);
	TestEqual(TEXT("after a processor without a hold-time function replaces one, the hold time continues from the unprocessed time"), FInputTestHelper::GetActionData(Data, TestAction).GetElapsedTime(), UnprocessedTime);

	ProcessingInput(Data).SetProcessor(Action, AHoldTimeProcessor());
	InputIsTicked(Data, TickDelta);
	InputIsTicked(Data, TickDelta);
	TestEqual(TEXT("An unevaluated action has no interval"), FInputActionInstance().GetEvaluationDeltaTime(), 0.f);
	float RestartedTime = 0.f;
	HoldTheAction(Data, 10, RestartedTime);
	TestEqual(TEXT("a press after a release starts its hold time from zero, not from the earlier press"), FInputTestHelper::GetActionData(Data, TestAction).GetElapsedTime(), RoundHoldTime(RestartedTime));
	AnInputIsInjected(Data, TestAction, FInputActionValue(0.5f));
	InputIsTicked(Data, TickDelta * 0.5f);
	TestEqual(TEXT("The next evaluation replaces the interval"), FInputTestHelper::GetActionData(Data, TestAction).GetEvaluationDeltaTime(), TickDelta * 0.5f);
	return true;
}
