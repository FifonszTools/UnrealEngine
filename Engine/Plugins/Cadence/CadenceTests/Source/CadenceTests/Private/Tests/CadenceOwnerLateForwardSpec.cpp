// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestOwnerInput.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::OwnerLateForwardSpec
{
	static const FVector PointerPosition(25.40, 14.29, 0.0);
	/** How many steps behind the step the server is at the late press is stamped: inside the ring, and behind what the server applied. */
	static constexpr int64 StepsLate = 3;
}

/** A player's own input that reaches the server after the step it was stamped for: the server raises it at once, and another client is told the step the server ran it in. */
BEGIN_DEFINE_SPEC(FCadenceOwnerLateForwardSpec, "Cadence.Tests.Input.OwnerLateForward", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<UCadenceTestOwnerInputComponent> ServerInput;
	int32 OwnerPlayerId = INDEX_NONE;

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode);
END_DEFINE_SPEC(FCadenceOwnerLateForwardSpec)

bool FCadenceOwnerLateForwardSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;

	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	Fixture.LagFrames = 2;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestOwnerInputGameMode");
	Options.bConnectObserver = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server and the clients within 300 ticks"));
		return false;
	}
	const bool bReady = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
		ServerInput = ServerPS ? ServerPS->FindComponentByClass<UCadenceTestOwnerInputComponent>() : nullptr;
		OwnerPlayerId = ServerPS ? ServerPS->GetPlayerId() : INDEX_NONE;
		return ServerInput.IsValid() && Fixture.TestWorld->IsServerObjectReplicated(ServerInput.Get())
			&& Fixture.TestWorld->FindReplicatedObjectOnClient(ServerInput.Get(), static_cast<uint32>(Fixture.ObserverId)) != nullptr;
	}, 300);
	if (!bReady)
	{
		AddError(TEXT("No owner input component on the server and on the observer within 300 ticks"));
		return false;
	}
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
	Fixture.Tick(30);
	return true;
}

void FCadenceOwnerLateForwardSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerLateForwardSpec;

	AfterEach([this]()
	{
		ServerInput.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent })
	{
		It(*FString::Printf(TEXT("another client holds a late press at the step the server ran it in (%s)"), FFrameTimes::Name(Mode)), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			UWorld* ServerWorld = Fixture.ServerContext.World;
			UWorld* ObserverWorld = Fixture.ObserverContext.World;
			UCadenceInputSubsystem* ServerCadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
			UCadenceInputSubsystem* ObserverCadenceInput = ObserverWorld ? ObserverWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
			const UCadenceStateCacheSubsystem* ObserverStateCache = UCadenceStateCacheSubsystem::GetActiveFor(ObserverWorld);
			UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
			const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
			const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
			if (ServerCadenceInput == nullptr || ObserverCadenceInput == nullptr || ObserverStateCache == nullptr || Server == nullptr || ServerPS == nullptr)
			{
				AddError(TEXT("A Cadence input subsystem, the observer's state cache or the owner's server side is missing"));
				return;
			}
			const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
			const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ObserverWorld);

			/** What the two hooks below record, shared with them. */
			struct FLateForwardState
			{
				/** Where the observer raised the press's Started: the instant of the frame it fired in, forward and in a resim. */
				double ObserverForwardInstant = -1.0;
				double ObserverResimInstant = -1.0;
				bool bSent = false;
				bool bAccepted = false;
				int64 SentInStep = 0;
				int32 FramesAfter = 0;
			};
			const TSharedRef<FLateForwardState> State = MakeShared<FLateForwardState>();
			const FDelegateHandle ObserverHandle = ObserverCadenceInput->OnClientRemoteInputFired.AddLambda(
				[this, State, Action, ObserverStateCache, StepSeconds](const APlayerState& SourcePS, const UInputAction* FiredAction, ETriggerEvent Event, const FCadenceInputEntry&, uint64 LocalFrame, bool bResim)
				{
					const FCadenceFrameMeta* Meta = ObserverStateCache->FindFrameMeta(LocalFrame);
					if (SourcePS.GetPlayerId() != OwnerPlayerId || FiredAction != Action || Event != ETriggerEvent::Started || Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
					{
						return;
					}
					double& Instant = bResim ? State->ObserverResimInstant : State->ObserverForwardInstant;
					if (Instant < 0.0)
					{
						Instant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
					}
				});

			/** The press reaches the server in a frame that has drained its input, stamped StepsLate steps behind the step that frame drained to. */
			const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
				[State, ServerWorld, ServerCadenceInput, Server, ServerPS, Action](UWorld* World, ELevelTick, float)
				{
					int64 DrainedStep = 0;
					double DrainedFraction = 0.0;
					if (World != ServerWorld || !ServerCadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
					{
						return;
					}
					if (State->bSent)
					{
						++State->FramesAfter;
						return;
					}
					State->SentInStep = DrainedStep;
					FVerseReplicatedInputEntry Input;
					Input.ServerFrame = static_cast<int32>(DrainedStep - StepsLate);
					Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
					Input.InputValue = PointerPosition;
					Input.TriggerEvent = ETriggerEvent::Started;
					State->bAccepted = ServerCadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
					Input.TriggerEvent = ETriggerEvent::Triggered;
					State->bAccepted &= ServerCadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
					State->bSent = true;
				});
			for (int32 Tick = 0; Tick < 400 && State->FramesAfter < 40; ++Tick)
			{
				Fixture.Tick(1);
			}
			FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
			ObserverCadenceInput->OnClientRemoteInputFired.Remove(ObserverHandle);

			double ServerRaisedAt = -1.0;
			int32 ServerRaisedForStep = INDEX_NONE;
			for (const FCadenceTestOwnerInputRaise& Raise : Server->ServerRaises)
			{
				if (Raise.Action.Get() == Action && Raise.Event == ETriggerEvent::Started && ServerRaisedAt < 0.0)
				{
					ServerRaisedAt = Raise.DrainedInstant;
					ServerRaisedForStep = Raise.ServerFrame;
				}
			}
			/** The step the observer's ring holds the press at: the oldest frame of the action it holds an active entry for. */
			uint64 ObserverStoredStep = TNumericLimits<uint64>::Max();
			for (int64 Step = State->SentInStep - StepsLate - 4; Step <= State->SentInStep + 8 && ObserverStoredStep == TNumericLimits<uint64>::Max(); ++Step)
			{
				const FCadenceInputEntry* Entry = Step > 0 ? ObserverCadenceInput->ReadEntry(OwnerPlayerId, static_cast<uint64>(Step), Action) : nullptr;
				if (Entry != nullptr && EnumHasAnyFlags(Entry->TriggerEventMask, ETriggerEvent::Started))
				{
					ObserverStoredStep = static_cast<uint64>(Step);
				}
			}
			AddInfo(FString::Printf(TEXT("OWNERLATE|%s|stamped for step %lld, reached the server in step %lld|server raised it at %.3f (for step %d)|observer holds its start at step %lld|observer raised Started at %.3f forward, %.3f in a resim"),
				FFrameTimes::Name(Mode), State->SentInStep - StepsLate, State->SentInStep, ServerRaisedAt, ServerRaisedForStep,
				ObserverStoredStep == TNumericLimits<uint64>::Max() ? static_cast<long long>(-1) : static_cast<long long>(ObserverStoredStep), State->ObserverForwardInstant, State->ObserverResimInstant));
			if (!TestTrue(TEXT("the press reached the server, and 40 frames ran after it, within 400 ticks"), State->bSent && State->FramesAfter >= 40)
				|| !TestTrue(TEXT("Cadence took the press to schedule"), State->bAccepted)
				|| !TestTrue(TEXT("the server raised the press's Started in the frame it arrived in"), ServerRaisedAt >= static_cast<double>(State->SentInStep) && ServerRaisedAt < static_cast<double>(State->SentInStep + 2))
				|| !TestTrue(TEXT("the observer holds the press's start"), ObserverStoredStep != TNumericLimits<uint64>::Max()))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the observer holds the start at the step the server ran it in (%.3f), not at the step it was stamped for: step %llu"), ServerRaisedAt, static_cast<unsigned long long>(ObserverStoredStep)),
				static_cast<double>(ObserverStoredStep) + 1.0 >= FMath::FloorToDouble(ServerRaisedAt));
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
