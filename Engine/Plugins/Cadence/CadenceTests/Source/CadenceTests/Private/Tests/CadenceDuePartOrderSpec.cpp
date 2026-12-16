// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestOwnerInput.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::DuePartOrderSpec
{
	/** A second Axis3D action beside the owner input component's pointer, stably named so it can be sent by reference. */
	static const UInputAction* GetSecondAction()
	{
		static const FName ActionName(TEXT("IA_CadenceTestsSecondPointer"));
		UPackage* Package = CreatePackage(TEXT("/Temp/CadenceTests"));
		Package->SetFlags(RF_Transient);
		if (UInputAction* Existing = FindObject<UInputAction>(Package, *ActionName.ToString()))
		{
			return Existing;
		}
		UInputAction* Action = NewObject<UInputAction>(Package, ActionName, RF_Public | RF_Standalone | RF_Transient);
		Action->ValueType = EInputActionValueType::Axis3D;
		Action->SetFlags(RF_WasLoaded);
		Action->AddToRoot();
		return Action;
	}
}

/** The order a server frame raises its sub-step input in: by the instant of each part, not by the order the parts were queued in. */
BEGIN_DEFINE_SPEC(FCadenceDuePartOrderSpec, "Cadence.Tests.Input.DueOrder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<UCadenceTestOwnerInputComponent> ServerInput;

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Schedules a press of the first action late in a step, then one of the second action early in the same step, and tells whether the server raised the second one's Started first. */
	bool RunTwoPresses(const TCHAR* ModeName, bool& bOutEarlyInstantFirst);
END_DEFINE_SPEC(FCadenceDuePartOrderSpec)

bool FCadenceDuePartOrderSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;

	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	Fixture.LagFrames = 2;
	Fixture.FrameTimes.Reset(Mode);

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
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
	Fixture.Tick(30);
	return true;
}

bool FCadenceDuePartOrderSpec::RunTwoPresses(const TCHAR* ModeName, bool& bOutEarlyInstantFirst)
{
	using namespace UE::Cadence::Tests::Private::DuePartOrderSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	if (CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state"));
		return false;
	}
	const UInputAction* LateAction = UCadenceTestOwnerInputComponent::GetPointerAction();
	const UInputAction* EarlyAction = GetSecondAction();

	/** What the hook below sends and counts, shared with it. */
	struct FSendState
	{
		bool bSent = false;
		bool bAccepted = false;
		int64 SentInStep = 0;
		int32 FramesAfter = 0;
	};
	const TSharedRef<FSendState> State = MakeShared<FSendState>();
	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[State, ServerWorld, CadenceInput, Server, ServerPS, LateAction, EarlyAction](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			if (State->bSent)
			{
				State->FramesAfter += (DrainedStep > State->SentInStep + 3) ? 1 : 0;
				return;
			}
			State->SentInStep = DrainedStep;
			/** Both for a step two ahead and close enough for one server frame to raise both: the action queued first has the later instant. */
			FVerseReplicatedInputEntry Input;
			Input.ServerFrame = static_cast<int32>(DrainedStep + 2);
			Input.InputValue = FVector(10.0, 20.0, 0.0);
			Input.TriggerEvent = ETriggerEvent::Started;
			Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.27f);
			State->bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *LateAction, Input, *Server);
			Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.23f);
			State->bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *EarlyAction, Input, *Server);
			State->bSent = true;
		});
	for (int32 Tick = 0; Tick < 400 && State->FramesAfter < 4; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	int32 LateIndex = INDEX_NONE;
	int32 EarlyIndex = INDEX_NONE;
	double LateDrained = -1.0;
	double EarlyDrained = -2.0;
	FString Sequence;
	for (int32 Index = 0; Index < Server->ServerRaises.Num(); ++Index)
	{
		const FCadenceTestOwnerInputRaise& Raise = Server->ServerRaises[Index];
		if (Raise.Event != ETriggerEvent::Started)
		{
			continue;
		}
		LateDrained = (Raise.Action.Get() == LateAction && LateIndex == INDEX_NONE) ? Raise.DrainedInstant : LateDrained;
		EarlyDrained = (Raise.Action.Get() == EarlyAction && EarlyIndex == INDEX_NONE) ? Raise.DrainedInstant : EarlyDrained;
		LateIndex = (Raise.Action.Get() == LateAction && LateIndex == INDEX_NONE) ? Index : LateIndex;
		EarlyIndex = (Raise.Action.Get() == EarlyAction && EarlyIndex == INDEX_NONE) ? Index : EarlyIndex;
		Sequence += FString::Printf(TEXT(" %s(step %d+%.2f)"), Raise.Action.Get() == EarlyAction ? TEXT("early") : TEXT("late"), Raise.ServerFrame, Raise.StepFraction);
	}
	AddInfo(FString::Printf(TEXT("DUEORDER|%s|both for step %lld, queued late then early|Started raised:%s"), ModeName, State->SentInStep + 2, *Sequence));
	if (!TestTrue(TEXT("both presses reached the server and four frames past their step ran within 400 ticks"), State->bSent && State->FramesAfter >= 4)
		|| !TestTrue(TEXT("Cadence took both presses to schedule"), State->bAccepted)
		|| !TestTrue(FString::Printf(TEXT("the server raised a Started for each action (%s)"), *Sequence), LateIndex != INDEX_NONE && EarlyIndex != INDEX_NONE)
		|| !TestTrue(TEXT("one server frame raised both, so their order is that frame's choice"), LateDrained == EarlyDrained))
	{
		return false;
	}
	bOutEarlyInstantFirst = EarlyIndex < LateIndex;
	return true;
}

void FCadenceDuePartOrderSpec::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		ServerInput.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));

		It(*(TEXT("two actions' presses in one step are raised by their instants, whichever was queued first") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			bool bEarlyInstantFirst = false;
			if (RunTwoPresses(FFrameTimes::Name(Mode), bEarlyInstantFirst))
			{
				TestTrue(TEXT("the press with the earlier instant is raised first"), bEarlyInstantFirst);
			}
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
