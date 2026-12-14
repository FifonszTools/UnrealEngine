// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Engine.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputAsyncListener.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerInputDebugging.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "InputSimulatedKeyForwardingTest.h"
#include "InputTestFramework.h"
#include "Misc/AutomationTest.h"

#include <atomic>

// The listener asks the engine for the first game player of the world. That needs a world that the
// engine knows about. Standalone test programs create their world without the engine, so this test is editor only.
constexpr auto AsyncListenerTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

namespace UE::Input::AsyncListenerTest
{
	struct FTestLane final : public IEnhancedInputAsyncListenerLane
	{
		virtual const TCHAR* GetConsumerNamePrefix() const override
		{
			return TEXT("AsyncListenerTestConsumer");
		}

		virtual bool ShouldRestrictMirrorToListenedActions() const override
		{
			return true;
		}

		virtual bool ShouldForwardSimulatedKeys() const override
		{
			return true;
		}
	};

	/**
	 * Evaluate skips the evaluation while garbage collection holds its lock, so one call can do nothing.
	 * This function tries again until an evaluation starts. It returns false if no evaluation started.
	 */
	static bool EvaluateOnce(FEnhancedInputAsyncListenerThreadState& ThreadState, const UEnhancedInputAsyncListener& Listener)
	{
		constexpr int32 MaxAttempts = 1000;
		const uint64 CountBefore = Listener.GetEvaluationCount();
		for (int32 Attempt = 0; Attempt < MaxAttempts && Listener.GetEvaluationCount() == CountBefore; ++Attempt)
		{
			ThreadState.Evaluate(1.0f / 60.0f);
		}
		return Listener.GetEvaluationCount() != CountBefore;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputAsyncListenerTest, "Input.System.AsyncListener", AsyncListenerTestFlags)

bool FInputAsyncListenerTest::RunTest(const FString& Parameters)
{
	using namespace UE::Input::AsyncListenerTest;

	UWorld* World =
	GIVEN(AnEmptyWorld());

	UControllablePlayer& Data =
	AND(AControllablePlayer(World));

	UInputAction* Action =
	AND(AnInputAction(Data, TEXT("AsyncListenerTestAction"), EInputActionValueType::Boolean));

	// Use a real local player subsystem, because the listener mirrors that type. Its player input is the
	// player input of the test player.
	ULocalPlayer* LocalPlayer = NewObject<ULocalPlayer>(GEngine);
	LocalPlayer->PlayerController = Data.Player;
	UEnhancedInputLocalPlayerSubsystem* Source = NewObject<UEnhancedInputLocalPlayerSubsystem>(LocalPlayer);

	int32 TriggeredCount = 0;
	UEnhancedInputComponent* Component = NewObject<UEnhancedInputComponent>(Data.Player);
	Component->BindActionInstanceLambda(Action, ETriggerEvent::Triggered,
		[&TriggeredCount](const FInputActionInstance&)
		{
			++TriggeredCount;
		});

	FTestLane Lane;
	UEnhancedInputAsyncListener* Listener = NewObject<UEnhancedInputAsyncListener>(World);
	Listener->Initialize(Lane);
	const TSharedPtr<FEnhancedInputAsyncListenerThreadState> ThreadState = Listener->GetThreadState();

	// 1 - Registration and the component stack accept each object once.
	TestTrue(TEXT("A subsystem registers"), Listener->RegisterEnhancedInputSubsystem(Source, UInputTestAsyncMirrorPlayerInput::StaticClass()));
	TestFalse(TEXT("The same subsystem does not register twice"), Listener->RegisterEnhancedInputSubsystem(Source, UInputTestAsyncMirrorPlayerInput::StaticClass()));
	TestEqual(TEXT("There is one registration"), Listener->GetNumRegistrations(), 1);
	TestTrue(TEXT("A null player resolves to the first registration"), Listener->HasTargetRegistration(nullptr));
	TestTrue(TEXT("A component is pushed"), Listener->PushInputComponent(Component, Source));
	TestFalse(TEXT("The same component is not pushed twice"), Listener->PushInputComponent(Component, Source));

	WHEN(Listener->StartContinuousInputInjectionForAction(Action, FInputActionValue(true), Source));

	// 2 - The listener evaluates nothing while the async route is off.
	AND(Listener->BeginUpdate(/*bGamePaused*/ false));
	AND(Listener->EndUpdate());
	AND(ThreadState->Evaluate(1.0f / 60.0f));
	TestEqual(TEXT("No evaluation starts while the route is off"), Listener->GetEvaluationCount(), static_cast<uint64>(0));
	TestEqual(TEXT("No handler fires while the route is off"), TriggeredCount, 0);

	// 3 - With the async route on, an evaluation applies the mirrored injection to the pushed component.
	WHEN(Listener->ActivateAsyncRoute());
	TestTrue(TEXT("An evaluation starts while the route is on"), EvaluateOnce(*ThreadState, *Listener));
	TestTrue(TEXT("The route is on"), Listener->IsAsyncRouteActive());
	TestEqual(TEXT("One evaluation started"), Listener->GetEvaluationCount(), static_cast<uint64>(1));
	TestEqual(TEXT("The injected action triggers on the pushed component"), TriggeredCount, 1);

	// 4 - The evaluation can run on another thread. Without multithreading, FThread does not run its function,
	// thus the game thread does this evaluation.
	bool bEvaluatedOnThread = false;
	if (FPlatformProcess::SupportsMultithreading())
	{
		FThread EvaluationThread(TEXT("AsyncListenerTest"),
			[ThreadState, Listener, &bEvaluatedOnThread]()
			{
				bEvaluatedOnThread = EvaluateOnce(*ThreadState, *Listener);
			});
		EvaluationThread.Join();
	}
	else
	{
		bEvaluatedOnThread = EvaluateOnce(*ThreadState, *Listener);
	}
	TestTrue(TEXT("An evaluation starts on another thread"), bEvaluatedOnThread);
	TestEqual(TEXT("A second evaluation started on another thread"), Listener->GetEvaluationCount(), static_cast<uint64>(2));
	TestEqual(TEXT("The injected action triggers again"), TriggeredCount, 2);

	// 5 - Stopping the injection on the source reaches the mirror without waiting for an update.
	WHEN(Listener->StopContinuousInputInjectionForAction(Action, Source));
	TestTrue(TEXT("A third evaluation starts"), EvaluateOnce(*ThreadState, *Listener));
	TestEqual(TEXT("A stopped injection no longer triggers"), TriggeredCount, 2);

	// 6 - Deactivation stops the evaluation.
	TestTrue(TEXT("The route deactivates when no evaluation is in flight"), Listener->DeactivateAsyncRoute(/*bBlockOnInFlightEvaluation*/ false));
	TestFalse(TEXT("The route is off"), Listener->IsAsyncRouteActive());
	WHEN(ThreadState->Evaluate(1.0f / 60.0f));
	TestEqual(TEXT("No evaluation starts after deactivation"), Listener->GetEvaluationCount(), static_cast<uint64>(3));

	// 7 - Tear down the listener.
	WHEN(Listener->PopInputComponent(Component));
	TestTrue(TEXT("The subsystem unregisters"), Listener->UnregisterEnhancedInputSubsystem(Source));
	TestFalse(TEXT("An unknown subsystem does not unregister"), Listener->UnregisterEnhancedInputSubsystem(Source));
	TestEqual(TEXT("No registration is left"), Listener->GetNumRegistrations(), 0);
	AND(Listener->ReleaseSources());
	AND(Listener->Reset());
	TestFalse(TEXT("Reset drops the thread state"), Listener->GetThreadState().IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputAsyncListenerTryEvaluateTest, "Input.System.AsyncListener.TryEvaluateAndOffGameThreadSafety", AsyncListenerTestFlags)

bool FInputAsyncListenerTryEvaluateTest::RunTest(const FString& Parameters)
{
	using namespace UE::Input::AsyncListenerTest;

	struct FContentionTestLane final : public IEnhancedInputAsyncListenerLane
	{
		FEventRef EnteredEvaluation;
		FEventRef ReleaseEvaluation;
		std::atomic<bool> bHoldEvaluation { false };
		std::atomic<bool> bReleasedBySignal { false };
		const UEnhancedPlayerInput* SourcePlayerInput = nullptr;
		float ObservedTimeDilation = 0.0f;
		float ObservedSourceTimeDilation = 0.0f;

		virtual const TCHAR* GetConsumerNamePrefix() const override
		{
			return TEXT("AsyncListenerTryEvalTestConsumer");
		}

		virtual bool ShouldRestrictMirrorToListenedActions() const override
		{
			return true;
		}

		virtual bool ShouldForwardSimulatedKeys() const override
		{
			return false;
		}

		virtual void EvaluateRegistrations(TArrayView<FEnhancedInputAsyncListenerRegistration> Registrations, float DeltaSeconds, bool bGamePaused) override
		{
			if (!Registrations.IsEmpty() && Registrations[0].PlayerInput != nullptr)
			{
				ObservedTimeDilation = Registrations[0].PlayerInput->GetEffectiveTimeDilation();
			}
			if (IsInGameThread() && SourcePlayerInput != nullptr)
			{
				ObservedSourceTimeDilation = SourcePlayerInput->GetEffectiveTimeDilation();
			}

			IEnhancedInputAsyncListenerLane::EvaluateRegistrations(Registrations, DeltaSeconds, bGamePaused);

			if (bHoldEvaluation.exchange(false, std::memory_order_acq_rel))
			{
				EnteredEvaluation->Trigger();
				bReleasedBySignal.store(ReleaseEvaluation->Wait(FTimespan::FromSeconds(5.0)), std::memory_order_release);
			}
		}
	};

	UWorld* World =
	GIVEN(AnEmptyWorld());

	UControllablePlayer& Data =
	AND(AControllablePlayer(World));

	UInputAction* Action =
	AND(AnInputAction(Data, TEXT("AsyncListenerTryEvalAction"), EInputActionValueType::Boolean));

	ULocalPlayer* LocalPlayer = NewObject<ULocalPlayer>(GEngine);
	LocalPlayer->PlayerController = Data.Player;
	UEnhancedInputLocalPlayerSubsystem* Source = NewObject<UEnhancedInputLocalPlayerSubsystem>(LocalPlayer);

	int32 TriggeredCount = 0;
	float ObservedLastTriggeredWorldTime = 0.0f;
	UEnhancedInputComponent* Component = NewObject<UEnhancedInputComponent>(Data.Player);
	Component->BindActionInstanceLambda(Action, ETriggerEvent::Triggered,
		[&TriggeredCount, &ObservedLastTriggeredWorldTime](const FInputActionInstance& Instance)
		{
			++TriggeredCount;
			ObservedLastTriggeredWorldTime = Instance.GetLastTriggeredWorldTime();
		});

	FContentionTestLane Lane;
	Lane.SourcePlayerInput = Source->GetPlayerInput();
	UEnhancedInputAsyncListener* Listener = NewObject<UEnhancedInputAsyncListener>(World);
	Listener->Initialize(Lane);
	const TSharedPtr<FEnhancedInputAsyncListenerThreadState> ThreadState = Listener->GetThreadState();

	TestTrue(TEXT("A subsystem registers"), Listener->RegisterEnhancedInputSubsystem(Source, UInputTestAsyncMirrorPlayerInput::StaticClass()));
	TestTrue(TEXT("A component is pushed"), Listener->PushInputComponent(Component, Source));
	WHEN(Listener->StartContinuousInputInjectionForAction(Action, FInputActionValue(true), Source));

	// 1 - TryEvaluate returns false while the route is off.
	TestFalse(TEXT("TryEvaluate returns false while route is off"), ThreadState->TryEvaluate(1.0f / 60.0f));
	TestEqual(TEXT("No evaluation started while route is off"), Listener->GetEvaluationCount(), static_cast<uint64>(0));

	// 2 - BeginUpdate snapshots world time dilation (not per-controller custom dilation) and world real time for off-GT evaluation.
	World->GetWorldSettings()->SetTimeDilation(0.5f);
	Data.Player->CustomTimeDilation = 0.25f;
	World->RealTimeSeconds = 100.0;
	AND(Listener->BeginUpdate(/*bGamePaused*/ false));
	AND(Listener->EndUpdate());

#if UE_PLAYER_INPUT_INCLUDE_DEBUG
	int32 DebugBroadcastCount = 0;
	FDelegateHandle DebugHandle = UE::Input::FPlayerInputDebugging::OnPlayerInputEventExecuted.AddLambda(
		[&DebugBroadcastCount](const UPlayerInput*, const UE::Input::FPlayerInputDebuggingArgs&)
		{
			++DebugBroadcastCount;
		});
#endif

	WHEN(Listener->ActivateAsyncRoute());
	bool bTryEvaluated = false;
	for (int32 Attempt = 0; Attempt < 1000 && !bTryEvaluated; ++Attempt)
	{
		bTryEvaluated = ThreadState->TryEvaluate(1.0f / 60.0f);
	}
	TestTrue(TEXT("TryEvaluate succeeds when active and uncontended"), bTryEvaluated);
	TestEqual(TEXT("Observed cached time dilation matches world dilation, not controller custom dilation"), Lane.ObservedTimeDilation, 0.5f);
	TestEqual(TEXT("Querying authoritative source input during GT evaluation scope still returns controller effective dilation"), Lane.ObservedSourceTimeDilation, 0.125f);
	TestEqual(TEXT("Injected action triggered"), TriggeredCount, 1);
	TestTrue(TEXT("LastTriggeredWorldTime reflects snapshotted world real time"), ObservedLastTriggeredWorldTime >= 100.0f);
#if UE_PLAYER_INPUT_INCLUDE_DEBUG
	TestEqual(TEXT("Async mirror evaluation does not broadcast debug delegates"), DebugBroadcastCount, 0);
	UE::Input::FPlayerInputDebugging::OnPlayerInputEventExecuted.Remove(DebugHandle);
#endif

	// 3 - TryEvaluate returns false without blocking when EvaluationLock is held by another thread.
	if (FPlatformProcess::SupportsMultithreading())
	{
		Lane.bReleasedBySignal.store(false, std::memory_order_relaxed);
		Lane.bHoldEvaluation.store(true, std::memory_order_release);
		FThread HoldingThread(TEXT("AsyncListenerTryEvalHold"),
			[ThreadState]()
			{
				ThreadState->Evaluate(1.0f / 60.0f);
			});

		const bool bWorkerEntered = Lane.EnteredEvaluation->Wait(FTimespan::FromSeconds(5.0));
		TestTrue(TEXT("Worker entered evaluation"), bWorkerEntered);
		if (bWorkerEntered)
		{
			TestFalse(TEXT("TryEvaluate returns false without blocking while EvaluationLock is held"), ThreadState->TryEvaluate(1.0f / 60.0f));
		}

		Lane.bHoldEvaluation.store(false, std::memory_order_release);
		Lane.ReleaseEvaluation->Trigger();
		HoldingThread.Join();
		if (bWorkerEntered)
		{
			TestTrue(TEXT("Worker was released without timing out"), Lane.bReleasedBySignal.load(std::memory_order_acquire));
		}
	}

	TestTrue(TEXT("Route deactivates"), Listener->DeactivateAsyncRoute(/*bBlockOnInFlightEvaluation*/ true));
	WHEN(Listener->PopInputComponent(Component));
	TestTrue(TEXT("Subsystem unregisters"), Listener->UnregisterEnhancedInputSubsystem(Source));
	AND(Listener->ReleaseSources());
	AND(Listener->Reset());

	return true;
}
