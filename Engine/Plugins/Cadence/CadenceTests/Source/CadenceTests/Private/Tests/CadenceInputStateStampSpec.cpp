// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestOwnerInput.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceInputReplicatedInputEntry.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::InputStateStampSpec
{
	static const FVector PointerPosition(25.40, 14.29, 0.0);
	/** The grid an input's instant and a state's stamp are both kept on, in steps. */
	static constexpr double Bucket = 1.0 / 256.0;
	static constexpr int32 NumClicks = 60;
	static constexpr int32 FramesBetweenEvents = 6;
}

/** A client fires another player's input from a restored server state's stamp on, so every input a server frame raised lies before the stamp of the state that frame leaves; the clicks are stamped where the server's next frame ends. */
BEGIN_DEFINE_SPEC(FCadenceInputStateStampSpec, "Cadence.Tests.Input.StateStamp", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<UCadenceTestOwnerInputComponent> ServerInput;
	FDelegateHandle PreActorTick;
	/** The raises the frame before's drain made, checked once that frame's stamp is known, and where the raises stood when the last hook ended. */
	int32 DrainRaisesBegin = 0;
	int32 DrainRaisesEnd = 0;
	int32 RaisesAfterHook = 0;
	int32 NumEvents = 0;
	int32 FramesUntilEvent = 0;
	bool bPrimed = false;
	bool bDown = false;
	uint64 NextSendIndex = 0;
	int32 NumChecked = 0;
	int32 NumInLastBucket = 0;
	int32 NumAtOrPastStamp = 0;
	TArray<FString> Examples;

	bool SetUpWorlds();
	/** Inside the server's tick, after the frame's drain: checks what the frame before raised against its stamp, then hands over the next event. */
	void StepServer();
	void RunClicks();
END_DEFINE_SPEC(FCadenceInputStateStampSpec)

bool FCadenceInputStateStampSpec::SetUpWorlds()
{
	using namespace UE::Cadence::Tests;

	Examples.Reset();
	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	Fixture.LagFrames = 2;
	Fixture.FrameTimes.Reset(FFrameTimes::EMode::Fixed);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestOwnerInputGameMode");
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server and the client within 300 ticks"));
		return false;
	}
	const bool bReady = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
		ServerInput = ServerPS ? ServerPS->FindComponentByClass<UCadenceTestOwnerInputComponent>() : nullptr;
		return ServerInput.IsValid();
	}, 300);
	if (!bReady)
	{
		AddError(TEXT("No owner input component on the server within 300 ticks"));
		return false;
	}

	/** Per-part raises at the stamped instant, whatever the machine's config says. */
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepDrainToStamp"), 1);
	Fixture.Tick(30);
	return true;
}

void FCadenceInputStateStampSpec::StepServer()
{
	using namespace UE::Cadence::Tests::Private::InputStateStampSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(ServerWorld);
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	int64 DrainedStep = 0;
	double DrainedFraction = 0.0;
	if (Cadence == nullptr || CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
	{
		return;
	}

	/** The stamp the frame before left its state at, which a <predicts> payload of that state carries. */
	int64 StampStep = 0;
	double StampFraction = 0.0;
	UCadenceSubsystem::DecodeStamp(Cadence->GetLastServerPredictedStateStamp(), StampStep, StampFraction);
	const double StampInstant = static_cast<double>(StampStep) + StampFraction;
	for (int32 Index = DrainRaisesBegin; Index < DrainRaisesEnd && Index < Server->ServerRaises.Num(); ++Index)
	{
		const FCadenceTestOwnerInputRaise& Raise = Server->ServerRaises[Index];
		if (!Raise.bScheduled || Raise.ServerFrame == INDEX_NONE)
		{
			continue;
		}
		const double RaiseInstant = static_cast<double>(Raise.ServerFrame) + static_cast<double>(Raise.StepFraction);
		++NumChecked;
		if (RaiseInstant >= StampInstant)
		{
			++NumAtOrPastStamp;
			if (Examples.Num() < 4)
			{
				Examples.Add(FString::Printf(TEXT("raised for %.5f in the frame whose state is stamped %.5f"), RaiseInstant, StampInstant));
			}
		}
		else if (StampInstant - RaiseInstant < 1.5 * Bucket)
		{
			++NumInLastBucket;
		}
	}
	/** A frame's drain raises its due input before the tick this runs in: what is new since the last hook is this frame's. */
	DrainRaisesBegin = RaisesAfterHook;
	DrainRaisesEnd = Server->ServerRaises.Num();

	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	FVerseReplicatedInputEntry Input;
	Input.SendIndex = ++NextSendIndex;
	if (!bPrimed)
	{
		/** A click stamped ahead of the server first: only a player whose input was applied before has a step to be held against. */
		Input.InputValue = PointerPosition;
		Input.ServerFrame = static_cast<int32>(DrainedStep + 2);
		Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
		Input.TriggerEvent = ETriggerEvent::Started;
		CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
		Input.TriggerEvent = ETriggerEvent::Triggered;
		CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
		Input.InputValue = FVector::ZeroVector;
		Input.ServerFrame = static_cast<int32>(DrainedStep + 3);
		Input.TriggerEvent = ETriggerEvent::Completed;
		CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
		bPrimed = true;
		FramesUntilEvent = 4 * FramesBetweenEvents;
	}
	else if (FramesUntilEvent > 0)
	{
		--FramesUntilEvent;
	}
	else if (NumEvents < 2 * NumClicks)
	{
		/** Where the next frame ends, on the grid: this frame's end, floored as its stamp is or one bucket on, plus a frame; the two guesses alternate. */
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ServerWorld);
		const double FrameSteps = (StepSeconds > 0.0) ? static_cast<double>(Fixture.LastFrameSet.Server) / StepSeconds : 0.0;
		const double FlooredDrain = FMath::FloorToDouble((static_cast<double>(DrainedStep) + DrainedFraction) / Bucket) * Bucket;
		const double NextEnd = FlooredDrain + (((NumEvents / 2) % 2 == 1) ? Bucket : 0.0) + FrameSteps;
		const double Target = FMath::FloorToDouble(NextEnd / Bucket) * Bucket;
		const double TargetStep = FMath::FloorToDouble(Target);
		Input.ServerFrame = static_cast<int32>(TargetStep);
		Input.ServerFrameFraction = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt32((Target - TargetStep) / Bucket), 0, 255));
		if (bDown)
		{
			Input.InputValue = FVector::ZeroVector;
			Input.TriggerEvent = ETriggerEvent::Completed;
			CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
		}
		else
		{
			Input.InputValue = PointerPosition;
			Input.TriggerEvent = ETriggerEvent::Started;
			CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			Input.TriggerEvent = ETriggerEvent::Triggered;
			CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
		}
		bDown = !bDown;
		++NumEvents;
		FramesUntilEvent = FramesBetweenEvents;
	}
	RaisesAfterHook = Server->ServerRaises.Num();
}

void FCadenceInputStateStampSpec::RunClicks()
{
	using namespace UE::Cadence::Tests::Private::InputStateStampSpec;

	DrainRaisesBegin = 0;
	DrainRaisesEnd = 0;
	RaisesAfterHook = ServerInput.IsValid() ? ServerInput->ServerRaises.Num() : 0;
	NumEvents = 0;
	FramesUntilEvent = 0;
	bPrimed = false;
	bDown = false;
	NumChecked = 0;
	NumInLastBucket = 0;
	NumAtOrPastStamp = 0;

	PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda([this](UWorld* World, ELevelTick, float)
	{
		if (World == Fixture.ServerContext.World)
		{
			StepServer();
		}
	});
	for (int32 Tick = 0; Tick < 3000 && NumEvents < 2 * NumClicks; ++Tick)
	{
		Fixture.Tick(1);
	}
	Fixture.Tick(4 * FramesBetweenEvents);
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
	PreActorTick.Reset();

	AddInfo(FString::Printf(TEXT("INPUTSTATESTAMP|clicks %d|raises checked %d|in the last 1/256 step before the stamp %d|at or past the stamp %d|%s"),
		NumClicks, NumChecked, NumInLastBucket, NumAtOrPastStamp, *FString::Join(Examples, TEXT("; "))));
}

void FCadenceInputStateStampSpec::Define()
{
	using namespace UE::Cadence::Tests::Private::InputStateStampSpec;

	AfterEach([this]()
	{
		if (PreActorTick.IsValid())
		{
			FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
			PreActorTick.Reset();
		}
		ServerInput.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	It("an input the server raised in a frame lies before the stamp of the state that frame leaves", [this]()
	{
		if (!SetUpWorlds())
		{
			return;
		}
		RunClicks();
		TestTrue(FString::Printf(TEXT("the server raised every click's Started, Triggered and Completed from a frame's drain (%d raises checked)"), NumChecked), NumChecked >= 3 * NumClicks);
		TestTrue(FString::Printf(TEXT("some input was stamped right before a frame's end (%d raises in the last 1/256 step)"), NumInLastBucket), NumInLastBucket > 0);
		TestEqual(FString::Printf(TEXT("no input was raised in a frame whose state is stamped at or before it (%s)"), *FString::Join(Examples, TEXT("; "))), NumAtOrPastStamp, 0);
	});

	/** The switch: off, a frame drains to its unfloored end, past the stamp its state gets, as before. */
	It("with cadence.VariableFrame.SubStepDrainToStamp 0 a frame raises input stamped at its state's stamp", [this]()
	{
		if (!TestNotNull(TEXT("cadence.VariableFrame.SubStepDrainToStamp exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.VariableFrame.SubStepDrainToStamp"))) || !SetUpWorlds())
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepDrainToStamp"), 0);
		RunClicks();
		TestTrue(FString::Printf(TEXT("with the switch off some input is raised in a frame whose state is stamped at it (%d)"), NumAtOrPastStamp), NumAtOrPastStamp > 0);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
