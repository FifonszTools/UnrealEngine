// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestOwnerInput.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec
{
	/** A pointer position in cm, as a screen-position action carries it while its button is down. */
	static const FVector PointerPosition(25.40, 14.29, 0.0);
	static constexpr double PositionTolerance = 0.01;

	static const TCHAR* KindName(const FCadenceTestOwnerInputRaise& Raise)
	{
		if (!Raise.bScheduled)
		{
			return TEXT("Unscheduled");
		}
		switch (Raise.Kind)
		{
		case ECadenceOwnerInputRaiseKind::Whole:
			return TEXT("Whole");
		case ECadenceOwnerInputRaiseKind::Part:
			return TEXT("Part");
		case ECadenceOwnerInputRaiseKind::WeightedMean:
			return TEXT("WeightedMean");
		case ECadenceOwnerInputRaiseKind::FrameEndLevel:
			return TEXT("FrameEndLevel");
		}
		return TEXT("Unknown");
	}

	static const TCHAR* EventName(ETriggerEvent Event)
	{
		switch (Event)
		{
		case ETriggerEvent::Started:
			return TEXT("Started");
		case ETriggerEvent::Triggered:
			return TEXT("Triggered");
		case ETriggerEvent::Ongoing:
			return TEXT("Ongoing");
		case ETriggerEvent::Completed:
			return TEXT("Completed");
		case ETriggerEvent::Canceled:
			return TEXT("Canceled");
		default:
			return TEXT("None");
		}
	}
}

/**
 * A player's own input whose value is a position (a pointer's screen position while its button is down, zero otherwise) reaches the
 * server's listeners with the position the owner raised: every Started and Triggered carries it exactly, whatever share of a server
 * frame the button was down for. Such an action is named in cadence.Input.PerPartActions; a level action that is not is raised as
 * its time-weighted mean over the server frame (cadence.VariableFrame.SubStepWeightLevels).
 */
BEGIN_DEFINE_SPEC(FCadenceOwnerInputPositionSpec, "Cadence.Tests.Input.OwnerPosition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<UCadenceTestOwnerInputComponent> ServerInput;
	TWeakObjectPtr<UCadenceTestOwnerInputComponent> ClientInput;

	/** The clicks the owner makes: each holds the button for the next entry of HoldFrames client frames, then leaves it up for GapFrames. */
	static constexpr int32 NumClicks = 20;
	static constexpr int32 DefaultGapFrames = 40;
	int32 GapFrames = DefaultGapFrames;
	int32 ClicksStarted = 0;
	int32 ClicksCompleted = 0;
	int32 HeldFramesLeft = 0;
	int32 GapFramesLeft = 0;
	bool bDown = false;
	float HeldSeconds = 0.0f;

	/** What another client's listeners were given for the owner's pointer action, forward frames only, in order. */
	struct FObserverEvent
	{
		ETriggerEvent Event = ETriggerEvent::None;
		FVector Value = FVector::ZeroVector;
	};
	TArray<FObserverEvent> ObserverEvents;
	FDelegateHandle ObserverHandle;
	TWeakObjectPtr<UCadenceInputSubsystem> ObserverCadenceInput;

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bWithObserver = false);
	/** Fails for every Started or Triggered the observer's listeners were given with a value that is not the pointer position. */
	void CheckObserverEvents(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** One client frame of the owner's input: a press, a held frame, a release or nothing, then the send. */
	void StepOwnerInput();
	/** Runs every click and lets the last one arrive. */
	void RunClicks(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Fails for every Started or Triggered the server raised with a value that is not the pointer position, and for a click count that is off. */
	void CheckServerRaises(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bEveryClickTriggers = true);
	/** Hands the server a press stamped past what its frame drained to, in the step that frame applied, then a release stamped before a drain, and checks when each is raised. */
	void RunHeldPress(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Under weighted levels: a press, a release raised at once, then a press held to its instant, which must be raised from the released level and not from the one the first press left. */
	void RunHeldPressAfterLateRelease(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Under weighted levels: a release whose end edge its frame raises after the step, then a press raised at once inside that frame, which comes after the edge and stands. */
	void RunLatePressInReleaseFrame(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** A held level the server let lapse, then the owner's next frame for a step already applied, stamped past the drain: the level resumes at that instant. */
	void RunHeldLevelAfterLapse(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** A release and a new press, both stamped past the drain in a step already applied: each is raised at its instant with its own events, the release first. */
	void RunHeldReleaseThenPress(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Under weighted levels: a release and a new press of one client frame, held to their instant as one part; the release's end is raised before the new press, which then stands. */
	void RunHeldRepressInOneFrame(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Under weighted levels: a listener of a frame's weighted raise disengages Cadence from inside it; the level that raise would have left is the disengage's to drop, and nothing is raised after it. */
	void RunDisengageInsideWeightedRaise(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Under weighted levels: a release and a new press stamped into one step the server has not applied yet; the frames after the press raise the level the press left. */
	void RunRepressInOneStep(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** A held release and then a new press stamped earlier in the same step, as a tick offset that moved back stamps it: the press is raised after the release, its two events at one instant. */
	void RunHeldPressStampedBeforeRelease(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Under weighted levels: a tap of one client frame, then a click whose press and release one server frame raises together; the click keeps its Started. */
	void RunClickAfterTap(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** A release held to its instant, then Cadence disengages before that instant: the release is raised at the disengage, once. */
	void RunHeldReleaseThenDisengage(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** The server's Cadence input subsystem, owner input component and player state for the injected cases; false, with an error, when one is missing. */
	bool FindServerSide(UCadenceInputSubsystem*& OutCadenceInput, UCadenceTestOwnerInputComponent*& OutServer, const APlayerState*& OutServerPS);
END_DEFINE_SPEC(FCadenceOwnerInputPositionSpec)

bool FCadenceOwnerInputPositionSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bWithObserver)
{
	using namespace UE::Cadence::Tests;

	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	Fixture.LagFrames = 2;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestOwnerInputGameMode");
	Options.bConnectObserver = bWithObserver;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server and the clients within 300 ticks"));
		return false;
	}

	const bool bReady = Fixture.TickUntil([this, bWithObserver]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		const APlayerController* ClientPC = Fixture.ClientContext.World ? Fixture.ClientContext.World->GetFirstPlayerController() : nullptr;
		const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
		const APlayerState* ClientPS = ClientPC ? ClientPC->PlayerState.Get() : nullptr;
		ServerInput = ServerPS ? ServerPS->FindComponentByClass<UCadenceTestOwnerInputComponent>() : nullptr;
		ClientInput = ClientPS ? ClientPS->FindComponentByClass<UCadenceTestOwnerInputComponent>() : nullptr;
		/** The observer has its copy of the owner's component, which hands the forwarded input to Cadence there. */
		const bool bObserverHasCopy = !bWithObserver || (ServerInput.IsValid() && Fixture.TestWorld->IsServerObjectReplicated(ServerInput.Get())
			&& Fixture.TestWorld->FindReplicatedObjectOnClient(ServerInput.Get(), static_cast<uint32>(Fixture.ObserverId)) != nullptr);
		/** The owner stamps its input with a server frame only once it knows its tick offset. */
		return ServerInput.IsValid() && ClientInput.IsValid() && bObserverHasCopy && ClientPC != nullptr && ClientPC->GetNetworkPhysicsTickOffsetAssigned();
	}, 300);
	if (!bReady)
	{
		AddError(TEXT("No owner input component on the server, the owning client and the observer, with a tick offset, within 300 ticks"));
		return false;
	}

	ObserverEvents.Reset();
	if (bWithObserver)
	{
		ObserverCadenceInput = Fixture.ObserverContext.World ? Fixture.ObserverContext.World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		const int32 OwnerPlayerId = (ServerPC && ServerPC->PlayerState) ? ServerPC->PlayerState->GetPlayerId() : INDEX_NONE;
		if (!ObserverCadenceInput.IsValid() || OwnerPlayerId == INDEX_NONE)
		{
			AddError(TEXT("The observer has no Cadence input subsystem, or the owner no player id"));
			return false;
		}
		ObserverHandle = ObserverCadenceInput->OnClientRemoteInputFired.AddLambda(
			[this, OwnerPlayerId](const APlayerState& SourcePS, const UInputAction* Action, ETriggerEvent Event, const FCadenceInputEntry& Entry, uint64 LocalFrame, bool bResim)
			{
				if (!bResim && SourcePS.GetPlayerId() == OwnerPlayerId && Action == UCadenceTestOwnerInputComponent::GetPointerAction())
				{
					ObserverEvents.Add({ Event, Entry.Value.Get<FVector>() });
				}
			});
	}

	/** The leads settle before anything is sent. */
	Fixture.Tick(30);
	return true;
}

void FCadenceOwnerInputPositionSpec::StepOwnerInput()
{
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceTestOwnerInputComponent* Client = ClientInput.Get();
	if (Client == nullptr)
	{
		return;
	}
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	/** The hold lengths, in client frames: a tap, short holds and longer ones, so presses and releases land everywhere in a server frame. */
	static const int32 HoldFrames[] = { 1, 2, 3, 5, 8 };

	if (bDown)
	{
		HeldSeconds += Fixture.LastFrameSet.Client;
		if (HeldFramesLeft > 0)
		{
			--HeldFramesLeft;
			Client->ClientReportInput(Action, PointerPosition, ETriggerEvent::Triggered, HeldSeconds);
		}
		else
		{
			/** The release: the action's value is zero again. */
			Client->ClientReportInput(Action, FVector::ZeroVector, ETriggerEvent::Completed, HeldSeconds);
			bDown = false;
			++ClicksCompleted;
			GapFramesLeft = GapFrames;
		}
	}
	else if (GapFramesLeft > 0)
	{
		--GapFramesLeft;
	}
	else if (ClicksStarted < NumClicks)
	{
		/** The press: the input stack reports Started and Triggered in the frame the value leaves zero. */
		HeldFramesLeft = HoldFrames[ClicksStarted % UE_ARRAY_COUNT(HoldFrames)] - 1;
		HeldSeconds = 0.0f;
		bDown = true;
		++ClicksStarted;
		Client->ClientReportInput(Action, PointerPosition, ETriggerEvent::Started, 0.0f);
		Client->ClientReportInput(Action, PointerPosition, ETriggerEvent::Triggered, 0.0f);
	}
	Client->ClientSend();
}

void FCadenceOwnerInputPositionSpec::RunClicks(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;

	ClicksStarted = 0;
	ClicksCompleted = 0;
	HeldFramesLeft = 0;
	GapFramesLeft = 0;
	bDown = false;

	/**
	 * The input is stepped inside each of the client's frames, where a player's input stack reports it: the server frame and the step
	 * fraction an input is stamped with are the frame's own there. Between two frames they belong to different frames.
	 */
	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda([this](UWorld* World, ELevelTick, float)
	{
		if (World == Fixture.ClientContext.World)
		{
			StepOwnerInput();
		}
	});
	for (int32 Tick = 0; Tick < 6000 && ClicksCompleted < NumClicks; ++Tick)
	{
		Fixture.Tick(1);
	}
	/** The last release arrives and is raised; StepOwnerInput only sends by now. */
	Fixture.Tick(120);
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
}

void FCadenceOwnerInputPositionSpec::CheckServerRaises(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bEveryClickTriggers)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	TestEqual(TEXT("the owner made every click"), ClicksCompleted, NumClicks);
	const UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	if (Server == nullptr)
	{
		AddError(TEXT("The server's owner input component is gone"));
		return;
	}

	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	int32 NumRaises = 0;
	int32 NumScheduled = 0;
	int32 NumStarted = 0;
	int32 NumTriggered = 0;
	int32 NumCompleted = 0;
	int32 NumScaledStarted = 0;
	int32 NumScaledTriggered = 0;
	/** Raises Cadence made of a sub-step part, the path the weighting sits on; a late input is raised whole and proves nothing about it. */
	int32 NumPartRaises = 0;
	/** Raises Cadence made at once of an input that arrived after its instant. */
	int32 NumWholeRaises = 0;
	/** Events out of order: a Started while the button is down, a Triggered or a Completed while it is up. */
	int32 NumOutOfOrder = 0;
	/** Raises Cadence made in a frame that had not reached the instant the owner stamped: the server's state then holds the input before the owner's frame for it, and the owner replays the input on top of that state. */
	int32 NumBeforeInstant = 0;
	FString BeforeInstantExamples;
	bool bServerDown = false;
	FString Sequence;
	TArray<FString> Examples;
	for (const FCadenceTestOwnerInputRaise& Raise : Server->ServerRaises)
	{
		if (Raise.Action.Get() != Action)
		{
			continue;
		}
		++NumRaises;
		NumScheduled += Raise.bScheduled ? 1 : 0;
		NumPartRaises += (Raise.bScheduled && Raise.Kind == ECadenceOwnerInputRaiseKind::Part) ? 1 : 0;
		NumWholeRaises += (Raise.bScheduled && Raise.Kind == ECadenceOwnerInputRaiseKind::Whole) ? 1 : 0;
		/** S, T and C for the events, lower case where the value is zero, with a dot between a press's end and the next. */
		const TCHAR* Letter = Raise.Event == ETriggerEvent::Started ? TEXT("S") : Raise.Event == ETriggerEvent::Triggered ? TEXT("T") : Raise.Event == ETriggerEvent::Completed ? TEXT("C.") : TEXT("?");
		Sequence += Raise.Value.IsNearlyZero() ? FString(Letter).ToLower() : FString(Letter);
		if (Raise.Event == ETriggerEvent::Started)
		{
			NumOutOfOrder += bServerDown ? 1 : 0;
			bServerDown = true;
		}
		else if (Raise.Event == ETriggerEvent::Completed || Raise.Event == ETriggerEvent::Canceled)
		{
			NumOutOfOrder += bServerDown ? 0 : 1;
			bServerDown = false;
		}
		else if (Raise.Event == ETriggerEvent::Triggered)
		{
			NumOutOfOrder += bServerDown ? 0 : 1;
		}
		NumStarted += Raise.Event == ETriggerEvent::Started ? 1 : 0;
		NumTriggered += Raise.Event == ETriggerEvent::Triggered ? 1 : 0;
		NumCompleted += Raise.Event == ETriggerEvent::Completed ? 1 : 0;
		const double RaiseInstant = static_cast<double>(Raise.ServerFrame) + static_cast<double>(Raise.StepFraction);
		if (Raise.bScheduled && Raise.ServerFrame != INDEX_NONE && Raise.DrainedInstant >= 0.0 && RaiseInstant >= Raise.DrainedInstant)
		{
			++NumBeforeInstant;
			if (NumBeforeInstant <= 4)
			{
				BeforeInstantExamples += FString::Printf(TEXT(" %s (%s) for %.3f in a frame drained to %.3f;"), EventName(Raise.Event), KindName(Raise), RaiseInstant, Raise.DrainedInstant);
			}
		}
		const bool bCarriesPosition = Raise.Event == ETriggerEvent::Started || Raise.Event == ETriggerEvent::Triggered || Raise.Event == ETriggerEvent::Ongoing;
		if (bCarriesPosition && !Raise.Value.Equals(PointerPosition, PositionTolerance))
		{
			NumScaledStarted += Raise.Event == ETriggerEvent::Started ? 1 : 0;
			NumScaledTriggered += Raise.Event == ETriggerEvent::Triggered ? 1 : 0;
			if (Examples.Num() < 6)
			{
				Examples.Add(FString::Printf(TEXT("%s (%s) at (%.2f, %.2f), %.2f of the position"), EventName(Raise.Event), KindName(Raise), Raise.Value.X, Raise.Value.Y, Raise.Value.X / PointerPosition.X));
			}
		}
	}

	AddInfo(FString::Printf(TEXT("OWNERPOSITION|%s|clicks %d, %d frames apart|server raises %d (%d by Cadence, %d of a part, %d whole)|Started %d, Triggered %d, Completed %d|off-position Started %d, Triggered %d|out of order %d|before their instant %d"),
		FFrameTimes::Name(Mode), NumClicks, GapFrames, NumRaises, NumScheduled, NumPartRaises, NumWholeRaises, NumStarted, NumTriggered, NumCompleted, NumScaledStarted, NumScaledTriggered, NumOutOfOrder, NumBeforeInstant));

	/** Without this the spec would pass on a server that never took the sub-step path. */
	TestTrue(TEXT("Cadence raised sub-step parts of the owner's input on the server"), NumPartRaises > 0);
	TestEqual(TEXT("the server raised one Started per click"), NumStarted, NumClicks);
	TestEqual(TEXT("the server raised one Completed per click"), NumCompleted, NumClicks);
	if (bEveryClickTriggers)
	{
		TestTrue(FString::Printf(TEXT("the server raised a Triggered for every click (%d)"), NumTriggered), NumTriggered >= NumClicks);
	}
	TestEqual(FString::Printf(TEXT("every press starts before it triggers and ends once, in that order (%s)"), *Sequence.Left(400)), NumOutOfOrder, 0);
	TestEqual(FString::Printf(TEXT("the server raises no input of the owner before the instant the owner stamped it with (%s)"), *BeforeInstantExamples), NumBeforeInstant, 0);
	TestEqual(FString::Printf(TEXT("no Started carries a value other than the pointer position (%s)"), *FString::Join(Examples, TEXT("; "))), NumScaledStarted, 0);
	TestEqual(FString::Printf(TEXT("no Triggered carries a value other than the pointer position (%s)"), *FString::Join(Examples, TEXT("; "))), NumScaledTriggered, 0);
}

void FCadenceOwnerInputPositionSpec::RunHeldPress(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	if (CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state"));
		return;
	}
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	/** One input handed to the server inside a frame, and the raises its component had recorded before and after the hand-over. */
	struct FInjected
	{
		bool bDone = false;
		bool bAccepted = false;
		int32 ServerFrame = INDEX_NONE;
		float Fraction = 0.0f;
		int32 RaisesBefore = 0;
		int32 RaisesAfter = 0;
		/** The arrival slack the hand-over alone sampled, in steps. */
		bool bSlackSampled = false;
		int32 SlackSteps = 0;
	};
	FInjected Press;
	FInjected Release;
	int32 FramesSincePress = 0;
	/** A click stamped ahead of the server comes first: only a player whose input was applied before has a step to be late or held against. */
	bool bPrimed = false;
	bool bPrimerAccepted = false;
	int64 PrimerReleaseStep = 0;
	/** The instants, in steps, the server had drained to in the frame that first showed a raise of the press and in the frame before it. */
	bool bPressRaiseSeen = false;
	int32 RaisesAtPressRaise = 0;
	double DrainedAtPressRaise = 0.0;
	double DrainedBeforePressRaise = 0.0;
	double LastDrainedInstant = 0.0;

	/** Inside the server's tick, after the frame's drain: where an input RPC of the frame is handed to Cadence. */
	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Press, &Release, &FramesSincePress, &bPrimed, &bPrimerAccepted, &PrimerReleaseStep, &bPressRaiseSeen, &RaisesAtPressRaise, &DrainedAtPressRaise, &DrainedBeforePressRaise, &LastDrainedInstant](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			/** A frame's drain raises its due parts before the tick this runs in, so a raise new here was made by this frame's drain. */
			const double DrainedInstant = static_cast<double>(DrainedStep) + DrainedFraction;
			if (Press.bDone && !bPressRaiseSeen && Server->ServerRaises.Num() > Press.RaisesAfter)
			{
				bPressRaiseSeen = true;
				RaisesAtPressRaise = Server->ServerRaises.Num();
				DrainedAtPressRaise = DrainedInstant;
				DrainedBeforePressRaise = LastDrainedInstant;
			}
			LastDrainedInstant = DrainedInstant;
			FVerseReplicatedInputEntry Input;
			if (!bPrimed)
			{
				Input.InputValue = PointerPosition;
				Input.ServerFrame = static_cast<int32>(DrainedStep + 2);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
				Input.TriggerEvent = ETriggerEvent::Started;
				bPrimerAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bPrimerAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				PrimerReleaseStep = DrainedStep + 3;
				Input.InputValue = FVector::ZeroVector;
				Input.ServerFrame = static_cast<int32>(PrimerReleaseStep);
				Input.TriggerEvent = ETriggerEvent::Completed;
				bPrimerAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				bPrimed = true;
				return;
			}
			if (!Press.bDone)
			{
				/** After the primer's release was raised, with room past the drain for an instant the wire's byte keeps after it. */
				if (DrainedStep < PrimerReleaseStep + 2 || DrainedFraction > 0.9)
				{
					return;
				}
				Input.InputValue = PointerPosition;
				Input.ServerFrame = static_cast<int32>(DrainedStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(static_cast<float>(DrainedFraction + 0.5 * (1.0 - DrainedFraction)));
				Press.ServerFrame = Input.ServerFrame;
				Press.Fraction = Input.GetStepFraction();
				Press.RaisesBefore = Server->ServerRaises.Num();
				/** What arrived before is read away, so the sample read after is the press's own. */
				int32 EarlierSlack = 0;
				CadenceInput->ConsumeServerInputSlack(ServerPS->GetPlayerId(), EarlierSlack);
				/** The input stack reports Started and Triggered in the frame the value leaves zero, as two events of one stamp. */
				Input.TriggerEvent = ETriggerEvent::Started;
				Press.bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				Press.bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Press.RaisesAfter = Server->ServerRaises.Num();
				Press.bSlackSampled = CadenceInput->ConsumeServerInputSlack(ServerPS->GetPlayerId(), Press.SlackSteps);
				Press.bDone = true;
				return;
			}
			/** The release follows the press's raise, however many frames the server takes to reach the press's instant. */
			if (Release.bDone || !bPressRaiseSeen || ++FramesSincePress < 4)
			{
				return;
			}
			/** Before the drain: in the step it ended in when the frame got into it, in the step before otherwise. */
			const bool bInDrainedStep = DrainedFraction >= 0.1;
			Input.InputValue = FVector::ZeroVector;
			Input.TriggerEvent = ETriggerEvent::Completed;
			Input.ServerFrame = static_cast<int32>(bInDrainedStep ? DrainedStep : DrainedStep - 1);
			Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(bInDrainedStep ? static_cast<float>(0.5 * DrainedFraction) : 0.5f);
			Release.ServerFrame = Input.ServerFrame;
			Release.Fraction = Input.GetStepFraction();
			Release.RaisesBefore = Server->ServerRaises.Num();
			int32 EarlierSlack = 0;
			CadenceInput->ConsumeServerInputSlack(ServerPS->GetPlayerId(), EarlierSlack);
			Release.bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			Release.RaisesAfter = Server->ServerRaises.Num();
			Release.bSlackSampled = CadenceInput->ConsumeServerInputSlack(ServerPS->GetPlayerId(), Release.SlackSteps);
			Release.bDone = true;
		});
	for (int32 Tick = 0; Tick < 300 && !Release.bDone; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
	Fixture.Tick(4);

	if (!TestTrue(TEXT("the server was handed the press and the release within 300 ticks"), Press.bDone && Release.bDone))
	{
		return;
	}
	/** The tick offset buffer grows on late input: a press the server raises at its own instant is none, a release it raises after its instant is. */
	TestTrue(FString::Printf(TEXT("the held press is an arrival in time, with no step spare (slack %d)"), Press.SlackSteps), Press.bSlackSampled && Press.SlackSteps == 0);
	TestTrue(FString::Printf(TEXT("the release stamped before the drain is a late arrival (slack %d)"), Release.SlackSteps), Release.bSlackSampled && Release.SlackSteps < 0);
	AddInfo(FString::Printf(TEXT("OWNERHELD|%s|press for %d+%.3f, raises %d -> %d|release for %d+%.3f, raises %d -> %d|raises in all %d"),
		FFrameTimes::Name(Mode), Press.ServerFrame, Press.Fraction, Press.RaisesBefore, Press.RaisesAfter, Release.ServerFrame, Release.Fraction, Release.RaisesBefore, Release.RaisesAfter, Server->ServerRaises.Num()));

	TestTrue(TEXT("Cadence took the primer click, the press and the release to schedule"), bPrimerAccepted && Press.bAccepted && Release.bAccepted);
	TestTrue(TEXT("the primer click was raised before the press was handed over"), Press.RaisesBefore >= 3 && Server->ServerRaises[Press.RaisesBefore - 1].Event == ETriggerEvent::Completed);
	TestEqual(TEXT("a press stamped past the frame's drain is not raised in the frame it arrives in"), Press.RaisesAfter, Press.RaisesBefore);

	/** The press's two events are the first the server raises after it arrived, as one part at the press's own instant. */
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	if (TestTrue(TEXT("the held press is raised once its instant is reached"), Raises.Num() >= Press.RaisesBefore + 2))
	{
		const FCadenceTestOwnerInputRaise& Started = Raises[Press.RaisesBefore];
		const FCadenceTestOwnerInputRaise& Triggered = Raises[Press.RaisesBefore + 1];
		TestTrue(FString::Printf(TEXT("the held press raises Started first (%s)"), EventName(Started.Event)), Started.Event == ETriggerEvent::Started);
		TestTrue(FString::Printf(TEXT("the held press raises Triggered after Started (%s)"), EventName(Triggered.Event)), Triggered.Event == ETriggerEvent::Triggered);
		for (const FCadenceTestOwnerInputRaise* Raise : { &Started, &Triggered })
		{
			TestTrue(FString::Printf(TEXT("the held %s is raised as a part (%s)"), EventName(Raise->Event), KindName(*Raise)), Raise->bScheduled && Raise->Kind == ECadenceOwnerInputRaiseKind::Part);
			TestEqual(FString::Printf(TEXT("the held %s is raised for the step it was stamped with"), EventName(Raise->Event)), Raise->ServerFrame, Press.ServerFrame);
			TestEqual(FString::Printf(TEXT("the held %s is raised at the fraction it was stamped with"), EventName(Raise->Event)), Raise->StepFraction, Press.Fraction);
			TestTrue(FString::Printf(TEXT("the held %s carries the pointer position"), EventName(Raise->Event)), Raise->Value.Equals(PointerPosition, PositionTolerance));
		}
	}
	/** Raised by the first frame whose drain passes the press's instant: not by one that ends at or before it, and not a frame later. */
	const double PressInstant = static_cast<double>(Press.ServerFrame) + static_cast<double>(Press.Fraction);
	if (TestTrue(TEXT("a server frame after the press arrived raised it"), bPressRaiseSeen))
	{
		TestTrue(TEXT("one frame's drain raised both events of the held press"), RaisesAtPressRaise >= Press.RaisesAfter + 2);
		TestTrue(FString::Printf(TEXT("the frame that raised the held press had drained past its instant (drained to %.3f, press at %.3f)"), DrainedAtPressRaise, PressInstant), DrainedAtPressRaise > PressInstant);
		TestTrue(FString::Printf(TEXT("the frame before the one that raised the held press had not drained past its instant (drained to %.3f, press at %.3f)"), DrainedBeforePressRaise, PressInstant), DrainedBeforePressRaise <= PressInstant);
	}

	int32 NumStarted = 0;
	for (int32 Index = Press.RaisesBefore; Index < Raises.Num(); ++Index)
	{
		NumStarted += Raises[Index].Event == ETriggerEvent::Started ? 1 : 0;
	}
	TestEqual(TEXT("the held press is raised once"), NumStarted, 1);

	/** The control: an instant the server already drained past is still raised at once, whole. */
	if (TestEqual(TEXT("a release stamped before the frame's drain is raised in the frame it arrives in"), Release.RaisesAfter, Release.RaisesBefore + 1))
	{
		const FCadenceTestOwnerInputRaise& Completed = Raises[Release.RaisesBefore];
		TestTrue(FString::Printf(TEXT("the late release raises Completed (%s)"), EventName(Completed.Event)), Completed.Event == ETriggerEvent::Completed);
		TestTrue(FString::Printf(TEXT("the late release is raised whole (%s)"), KindName(Completed)), Completed.bScheduled && Completed.Kind == ECadenceOwnerInputRaiseKind::Whole);
	}
}

void FCadenceOwnerInputPositionSpec::RunHeldPressAfterLateRelease(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	if (CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state"));
		return;
	}
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	/** The first press holds another position than the second, so a mean with the level it left is told from the second's own. */
	const FVector FirstPosition = PointerPosition * 2.0;

	enum class EPhase : uint8
	{
		FirstPress,
		LateRelease,
		HeldPress,
		Done,
	};
	EPhase Phase = EPhase::FirstPress;
	bool bAccepted = true;
	int64 FirstPressStep = 0;
	int32 FramesSinceRelease = 0;
	int32 ReleaseRaisesBefore = 0;
	int32 ReleaseRaisesAfter = 0;
	int32 PressStep = INDEX_NONE;
	int32 PressRaisesBefore = 0;
	int32 PressRaisesAfter = 0;
	bool bPressRaiseSeen = false;
	double DrainedAtPressRaise = 0.0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, FirstPosition, &Phase, &bAccepted, &FirstPressStep, &FramesSinceRelease, &ReleaseRaisesBefore, &ReleaseRaisesAfter, &PressStep, &PressRaisesBefore, &PressRaisesAfter, &bPressRaiseSeen, &DrainedAtPressRaise](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			if (Phase == EPhase::Done && !bPressRaiseSeen && Server->ServerRaises.Num() > PressRaisesAfter)
			{
				bPressRaiseSeen = true;
				DrainedAtPressRaise = static_cast<double>(DrainedStep) + DrainedFraction;
			}
			FVerseReplicatedInputEntry Input;
			if (Phase == EPhase::FirstPress)
			{
				/** Stamped ahead of the server, so it is raised through the weighting and leaves its level there. */
				FirstPressStep = DrainedStep + 2;
				Input.InputValue = FirstPosition;
				Input.ServerFrame = static_cast<int32>(FirstPressStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Phase = EPhase::LateRelease;
			}
			else if (Phase == EPhase::LateRelease)
			{
				if (DrainedStep < FirstPressStep + 2)
				{
					return;
				}
				/** Before the drain, so the server raises it at once and whole: in the step it ended in when the frame got into it, in the step before otherwise. */
				const bool bInDrainedStep = DrainedFraction >= 0.1;
				Input.InputValue = FVector::ZeroVector;
				Input.TriggerEvent = ETriggerEvent::Completed;
				Input.ServerFrame = static_cast<int32>(bInDrainedStep ? DrainedStep : DrainedStep - 1);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(bInDrainedStep ? static_cast<float>(0.5 * DrainedFraction) : 0.5f);
				ReleaseRaisesBefore = Server->ServerRaises.Num();
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				ReleaseRaisesAfter = Server->ServerRaises.Num();
				Phase = EPhase::HeldPress;
			}
			else if (Phase == EPhase::HeldPress)
			{
				/** Early in a step and just past the drain, so the frame that raises it ends in the same step and no level carried into the next joins it. */
				if (++FramesSinceRelease < 3 || DrainedFraction > 0.3)
				{
					return;
				}
				Input.InputValue = PointerPosition;
				Input.ServerFrame = static_cast<int32>(DrainedStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(static_cast<float>(DrainedFraction + 0.05));
				PressStep = Input.ServerFrame;
				PressRaisesBefore = Server->ServerRaises.Num();
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				PressRaisesAfter = Server->ServerRaises.Num();
				Phase = EPhase::Done;
			}
		});
	for (int32 Tick = 0; Tick < 400 && !bPressRaiseSeen; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed both presses and the release, and raised the second press, within 400 ticks"), Phase == EPhase::Done && bPressRaiseSeen))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	AddInfo(FString::Printf(TEXT("OWNERHELDWEIGHTED|%s|release raises %d -> %d|press for step %d, raises %d -> %d, raised by a frame drained to %.3f|raises in all %d"),
		FFrameTimes::Name(Mode), ReleaseRaisesBefore, ReleaseRaisesAfter, PressStep, PressRaisesBefore, PressRaisesAfter, DrainedAtPressRaise, Raises.Num()));

	TestTrue(TEXT("Cadence took both presses and the release to schedule"), bAccepted);
	TestTrue(TEXT("the first press was raised before the release was handed over"), Raises.Num() > 0 && Raises[0].Event == ETriggerEvent::Started && ReleaseRaisesBefore >= 2);
	TestEqual(TEXT("the release stamped before the frame's drain is raised in the frame it arrives in"), ReleaseRaisesAfter, ReleaseRaisesBefore + 1);
	TestEqual(TEXT("the press stamped past the frame's drain is not raised in the frame it arrives in"), PressRaisesAfter, PressRaisesBefore);
	TestTrue(TEXT("the second press was raised with a Started"), Raises.IsValidIndex(PressRaisesBefore) && Raises[PressRaisesBefore].Event == ETriggerEvent::Started);
	/** A frame that ends in the next step would raise the press with the level carried into that step, weighted for another reason: no mode's frame times do, and one that did would prove nothing. */
	if (DrainedAtPressRaise >= static_cast<double>(PressStep + 1))
	{
		AddError(TEXT("OWNERHELDWEIGHTED|the frame that raised the press ended in the next step: its value was not checked"));
		return;
	}
	int32 NumOffPosition = 0;
	FString Examples;
	for (int32 Index = PressRaisesBefore; Index < Raises.Num(); ++Index)
	{
		const FCadenceTestOwnerInputRaise& Raise = Raises[Index];
		const bool bCarriesPosition = Raise.Event == ETriggerEvent::Started || Raise.Event == ETriggerEvent::Triggered;
		if (bCarriesPosition && !Raise.Value.Equals(PointerPosition, PositionTolerance))
		{
			++NumOffPosition;
			Examples += FString::Printf(TEXT(" %s (%s) at %.2f of the position;"), EventName(Raise.Event), KindName(Raise), Raise.Value.X / PointerPosition.X);
		}
	}
	TestEqual(FString::Printf(TEXT("the press after the release carries its own position, not a mean with the level the release ended (%s)"), *Examples), NumOffPosition, 0);
}

void FCadenceOwnerInputPositionSpec::RunLatePressInReleaseFrame(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	if (CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state"));
		return;
	}
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	enum class EPhase : uint8
	{
		Press,
		Release,
		LatePress,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	/** Where the raises of the attempt that fit begin: an attempt whose release's frame left no room for a stamp between the two starts over with a new press. */
	int32 RaisesAtAttempt = 0;
	int64 PressStep = 0;
	int64 ReleaseStep = 0;
	float ReleaseFraction = 0.0f;
	int32 RaisesBefore = 0;
	int32 RaisesAfter = 0;
	int32 FramesAfter = 0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &RaisesAtAttempt, &PressStep, &ReleaseStep, &ReleaseFraction, &RaisesBefore, &RaisesAfter, &FramesAfter](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			FVerseReplicatedInputEntry Input;
			if (Phase == EPhase::Press)
			{
				PressStep = DrainedStep + 2;
				RaisesAtAttempt = Server->ServerRaises.Num();
				Input.InputValue = PointerPosition;
				Input.ServerFrame = static_cast<int32>(PressStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Phase = EPhase::Release;
			}
			else if (Phase == EPhase::Release)
			{
				if (DrainedStep < PressStep + 2)
				{
					return;
				}
				/** Stamped ahead of the server and early in its step, so a frame's drain raises it as a mean and leaves the end edge for after the step. */
				ReleaseStep = DrainedStep + 2;
				Input.InputValue = FVector::ZeroVector;
				Input.TriggerEvent = ETriggerEvent::Completed;
				Input.ServerFrame = static_cast<int32>(ReleaseStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.1f);
				ReleaseFraction = Input.GetStepFraction();
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Phase = EPhase::LatePress;
			}
			else if (Phase == EPhase::LatePress)
			{
				/** The frame whose drain passed the release: its tick is where an input stamped after the release and before the drain arrives late. */
				const bool bReleaseDrained = DrainedStep > ReleaseStep || (DrainedStep == ReleaseStep && DrainedFraction > static_cast<double>(ReleaseFraction));
				if (!bReleaseDrained)
				{
					return;
				}
				if (DrainedStep != ReleaseStep || DrainedFraction - static_cast<double>(ReleaseFraction) < 0.04)
				{
					Phase = EPhase::Press;
					return;
				}
				Input.InputValue = PointerPosition;
				Input.ServerFrame = static_cast<int32>(ReleaseStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(static_cast<float>(0.5 * (static_cast<double>(ReleaseFraction) + DrainedFraction)));
				RaisesBefore = Server->ServerRaises.Num();
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				RaisesAfter = Server->ServerRaises.Num();
				Phase = EPhase::Done;
			}
			else
			{
				++FramesAfter;
			}
		});
	for (int32 Tick = 0; Tick < 1200 && FramesAfter < 6; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed a press, a release and a late press stamped between the release and its frame's end, within 1200 ticks"), Phase == EPhase::Done && FramesAfter >= 6))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	FString Sequence;
	int32 NumCompleted = 0;
	int32 LastCompleted = INDEX_NONE;
	for (int32 Index = RaisesAtAttempt; Index < Raises.Num(); ++Index)
	{
		Sequence += FString::Printf(TEXT(" %s(%s)"), EventName(Raises[Index].Event), KindName(Raises[Index]));
		if (Raises[Index].Event == ETriggerEvent::Completed || Raises[Index].Event == ETriggerEvent::Canceled)
		{
			++NumCompleted;
			LastCompleted = Index;
		}
	}
	AddInfo(FString::Printf(TEXT("OWNERLATEINRELEASE|%s|release for %lld+%.3f|late press raises %d -> %d|raises:%s"), FFrameTimes::Name(Mode), ReleaseStep, ReleaseFraction, RaisesBefore, RaisesAfter, *Sequence.Left(600)));
	TestTrue(TEXT("Cadence took the press, the release and the late press to schedule"), bAccepted);
	/** The release's end edge, due after the step, is raised before the press that arrived in its frame; then the press, whole. */
	if (TestEqual(FString::Printf(TEXT("the late press's hand-over raises the release's end edge and the press (%s)"), *Sequence.Left(400)), RaisesAfter, RaisesBefore + 3))
	{
		TestTrue(FString::Printf(TEXT("the release's Completed comes first (%s)"), EventName(Raises[RaisesBefore].Event)), Raises[RaisesBefore].Event == ETriggerEvent::Completed);
		TestTrue(FString::Printf(TEXT("then the late press's Started, whole (%s, %s)"), EventName(Raises[RaisesBefore + 1].Event), KindName(Raises[RaisesBefore + 1])), Raises[RaisesBefore + 1].Event == ETriggerEvent::Started && Raises[RaisesBefore + 1].Kind == ECadenceOwnerInputRaiseKind::Whole);
		TestTrue(FString::Printf(TEXT("then its Triggered (%s)"), EventName(Raises[RaisesBefore + 2].Event)), Raises[RaisesBefore + 2].Event == ETriggerEvent::Triggered);
	}
	TestEqual(FString::Printf(TEXT("the first activation ends once (%s)"), *Sequence.Left(400)), NumCompleted, 1);
	TestTrue(FString::Printf(TEXT("nothing ends the late press's activation (%s)"), *Sequence.Left(400)), LastCompleted <= RaisesBefore);
}

void FCadenceOwnerInputPositionSpec::RunHeldLevelAfterLapse(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	const IConsoleVariable* MaxHeldForwardCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.MaxHeldForwardFrames"));
	if (CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr || MaxHeldForwardCVar == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state, or cadence.Input.MaxHeldForwardFrames is gone"));
		return;
	}
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	const int32 MaxHeldForward = MaxHeldForwardCVar->GetInt();
	if (MaxHeldForward < 0)
	{
		AddInfo(TEXT("OWNERLAPSE|cadence.Input.MaxHeldForwardFrames is unbounded: a held level never lapses"));
		return;
	}

	enum class EPhase : uint8
	{
		Press,
		Lapse,
		Resume,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	int64 PressStep = 0;
	/** The raises the server had made two steps before the resume: more by the resume means the level had not lapsed. */
	int32 RaisesAtLapse = 0;
	int32 ResumeStep = INDEX_NONE;
	float ResumeFraction = 0.0f;
	int32 RaisesBefore = 0;
	int32 RaisesAfter = 0;
	bool bResumeRaiseSeen = false;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, MaxHeldForward, &Phase, &bAccepted, &PressStep, &RaisesAtLapse, &ResumeStep, &ResumeFraction, &RaisesBefore, &RaisesAfter, &bResumeRaiseSeen](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			FVerseReplicatedInputEntry Input;
			Input.InputValue = PointerPosition;
			if (Phase == EPhase::Press)
			{
				PressStep = DrainedStep + 2;
				Input.ServerFrame = static_cast<int32>(PressStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Phase = EPhase::Lapse;
			}
			else if (Phase == EPhase::Lapse)
			{
				/** Past the steps the server holds a level forward through with nothing new from its owner. */
				if (DrainedStep >= PressStep + MaxHeldForward + 3)
				{
					RaisesAtLapse = Server->ServerRaises.Num();
					Phase = EPhase::Resume;
				}
			}
			else if (Phase == EPhase::Resume)
			{
				if (DrainedStep < PressStep + MaxHeldForward + 5 || DrainedFraction > 0.9)
				{
					return;
				}
				/** The owner still holds the level: its frame for the step the server just applied idle, stamped past the drain, brings no edge and no change. */
				Input.ServerFrame = static_cast<int32>(DrainedStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(static_cast<float>(DrainedFraction + 0.5 * (1.0 - DrainedFraction)));
				Input.TriggerEvent = ETriggerEvent::Triggered;
				ResumeStep = Input.ServerFrame;
				ResumeFraction = Input.GetStepFraction();
				RaisesBefore = Server->ServerRaises.Num();
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				RaisesAfter = Server->ServerRaises.Num();
				Phase = EPhase::Done;
			}
			else if (!bResumeRaiseSeen && Server->ServerRaises.Num() > RaisesAfter)
			{
				bResumeRaiseSeen = true;
			}
		});
	for (int32 Tick = 0; Tick < 600 && !bResumeRaiseSeen; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the press and the resumed level, and raised again, within 600 ticks"), Phase == EPhase::Done && bResumeRaiseSeen))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	const FCadenceTestOwnerInputRaise& Resumed = Raises[RaisesAfter];
	AddInfo(FString::Printf(TEXT("OWNERLAPSE|%s|held forward %d steps|raises at the lapse %d, at the resume %d -> %d|resume for %d+%.3f|next raise %s (%s) for %d+%.3f"),
		FFrameTimes::Name(Mode), MaxHeldForward, RaisesAtLapse, RaisesBefore, RaisesAfter, ResumeStep, ResumeFraction, EventName(Resumed.Event), KindName(Resumed), Resumed.ServerFrame, Resumed.StepFraction));
	if (RaisesBefore != RaisesAtLapse)
	{
		AddError(TEXT("OWNERLAPSE|the server still raised the level when the owner resumed it: there was no lapse, and nothing was checked"));
		return;
	}
	TestTrue(TEXT("Cadence took the press and the resumed level to schedule"), bAccepted);
	TestEqual(TEXT("the resumed level, stamped past the frame's drain, is not raised in the frame it arrives in"), RaisesAfter, RaisesBefore);
	TestTrue(FString::Printf(TEXT("the server's next raise is the resumed level's Triggered, as a part (%s, %s)"), EventName(Resumed.Event), KindName(Resumed)), Resumed.Event == ETriggerEvent::Triggered && Resumed.bScheduled && Resumed.Kind == ECadenceOwnerInputRaiseKind::Part);
	TestEqual(TEXT("the resumed level is raised for the step it was stamped with, not held back to the next"), Resumed.ServerFrame, ResumeStep);
	TestEqual(TEXT("the resumed level is raised at the fraction it was stamped with"), Resumed.StepFraction, ResumeFraction);
	TestTrue(TEXT("the resumed level carries the pointer position"), Resumed.Value.Equals(PointerPosition, PositionTolerance));
	TestTrue(FString::Printf(TEXT("the resumed level is raised by a frame drained past its instant (drained to %.3f)"), Resumed.DrainedInstant), Resumed.DrainedInstant > static_cast<double>(ResumeStep) + static_cast<double>(ResumeFraction));
}

void FCadenceOwnerInputPositionSpec::RunHeldReleaseThenPress(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	if (CadenceInput == nullptr || Server == nullptr || ServerPS == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state"));
		return;
	}
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	enum class EPhase : uint8
	{
		Press,
		ReleaseThenPress,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	int64 PressStep = 0;
	int32 HeldStep = INDEX_NONE;
	float ReleaseFraction = 0.0f;
	float PressFraction = 0.0f;
	int32 RaisesBefore = 0;
	int32 RaisesAfter = 0;
	int32 FramesAfter = 0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &PressStep, &HeldStep, &ReleaseFraction, &PressFraction, &RaisesBefore, &RaisesAfter, &FramesAfter](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			FVerseReplicatedInputEntry Input;
			if (Phase == EPhase::Press)
			{
				PressStep = DrainedStep + 2;
				Input.InputValue = PointerPosition;
				Input.ServerFrame = static_cast<int32>(PressStep);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(0.5f);
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Phase = EPhase::ReleaseThenPress;
			}
			else if (Phase == EPhase::ReleaseThenPress)
			{
				/** Room past the drain for two instants the wire's byte keeps apart. */
				if (DrainedStep < PressStep + 2 || DrainedFraction > 0.7)
				{
					return;
				}
				const double Room = 1.0 - DrainedFraction;
				HeldStep = static_cast<int32>(DrainedStep);
				RaisesBefore = Server->ServerRaises.Num();
				Input.ServerFrame = HeldStep;
				Input.InputValue = FVector::ZeroVector;
				Input.TriggerEvent = ETriggerEvent::Completed;
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(static_cast<float>(DrainedFraction + Room / 3.0));
				ReleaseFraction = Input.GetStepFraction();
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.InputValue = PointerPosition;
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(static_cast<float>(DrainedFraction + 2.0 * Room / 3.0));
				PressFraction = Input.GetStepFraction();
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				RaisesAfter = Server->ServerRaises.Num();
				Phase = EPhase::Done;
			}
			else
			{
				++FramesAfter;
			}
		});
	for (int32 Tick = 0; Tick < 400 && FramesAfter < 8; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the press, then the release and the new press, within 400 ticks"), Phase == EPhase::Done && FramesAfter >= 8))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	FString Sequence;
	int32 NumEnded = 0;
	for (int32 Index = RaisesBefore; Index < Raises.Num(); ++Index)
	{
		Sequence += FString::Printf(TEXT(" %s(%s %d+%.3f)"), EventName(Raises[Index].Event), KindName(Raises[Index]), Raises[Index].ServerFrame, Raises[Index].StepFraction);
		NumEnded += (Raises[Index].Event == ETriggerEvent::Completed || Raises[Index].Event == ETriggerEvent::Canceled) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("OWNERRELEASEPRESS|%s|release for %d+%.3f, press for %d+%.3f|raises %d -> %d|after:%s"), FFrameTimes::Name(Mode), HeldStep, ReleaseFraction, HeldStep, PressFraction, RaisesBefore, RaisesAfter, *Sequence.Left(600)));

	TestTrue(TEXT("Cadence took the press, the release and the new press to schedule"), bAccepted);
	TestEqual(TEXT("neither the release nor the new press, both stamped past the frame's drain, is raised in the frame they arrive in"), RaisesAfter, RaisesBefore);
	/** Under weighted levels a frame that reaches the release alone raises its mean first, so the events are looked up rather than counted off. */
	int32 EndIndex = INDEX_NONE;
	int32 StartIndex = INDEX_NONE;
	int32 TriggerIndex = INDEX_NONE;
	for (int32 Index = RaisesAfter; Index < Raises.Num(); ++Index)
	{
		const ETriggerEvent Event = Raises[Index].Event;
		if (EndIndex == INDEX_NONE && (Event == ETriggerEvent::Completed || Event == ETriggerEvent::Canceled))
		{
			EndIndex = Index;
		}
		else if (StartIndex == INDEX_NONE && Event == ETriggerEvent::Started)
		{
			StartIndex = Index;
		}
		else if (StartIndex != INDEX_NONE && TriggerIndex == INDEX_NONE && Event == ETriggerEvent::Triggered)
		{
			TriggerIndex = Index;
		}
	}
	if (TestTrue(FString::Printf(TEXT("the release's end, the new press's Started and its Triggered are all raised (%s)"), *Sequence.Left(400)), EndIndex != INDEX_NONE && StartIndex != INDEX_NONE && TriggerIndex != INDEX_NONE))
	{
		const FCadenceTestOwnerInputRaise& Ended = Raises[EndIndex];
		const FCadenceTestOwnerInputRaise& Started = Raises[StartIndex];
		const FCadenceTestOwnerInputRaise& Triggered = Raises[TriggerIndex];
		TestTrue(FString::Printf(TEXT("the release's Completed comes before the new press's Started (%s)"), *Sequence.Left(400)), Ended.Event == ETriggerEvent::Completed && EndIndex < StartIndex);
		TestTrue(FString::Printf(TEXT("the new press's Started and Triggered carry the position (%s)"), *Sequence.Left(400)), Started.Value.Equals(PointerPosition, PositionTolerance) && Triggered.Value.Equals(PointerPosition, PositionTolerance));
		/** Raised as parts, each names its own instant and is raised by a frame that drained past it. */
		if (Ended.Kind == ECadenceOwnerInputRaiseKind::Part)
		{
			TestTrue(FString::Printf(TEXT("the release is raised for its own instant, by a frame drained past it (%s)"), *Sequence.Left(400)), Ended.ServerFrame == HeldStep && Ended.StepFraction == ReleaseFraction && Ended.DrainedInstant > static_cast<double>(HeldStep) + static_cast<double>(ReleaseFraction));
		}
		if (Started.Kind == ECadenceOwnerInputRaiseKind::Part)
		{
			TestTrue(FString::Printf(TEXT("the new press is raised for its own instant, by a frame drained past it (%s)"), *Sequence.Left(400)), Started.ServerFrame == HeldStep && Started.StepFraction == PressFraction && Triggered.StepFraction == PressFraction && Started.DrainedInstant > static_cast<double>(HeldStep) + static_cast<double>(PressFraction));
		}
	}
	TestEqual(FString::Printf(TEXT("the first activation ends once and nothing ends the new one (%s)"), *Sequence.Left(400)), NumEnded, 1);
}

bool FCadenceOwnerInputPositionSpec::FindServerSide(UCadenceInputSubsystem*& OutCadenceInput, UCadenceTestOwnerInputComponent*& OutServer, const APlayerState*& OutServerPS)
{
	UWorld* ServerWorld = Fixture.ServerContext.World;
	OutCadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	OutServer = ServerInput.Get();
	const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
	OutServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
	if (OutCadenceInput == nullptr || OutServer == nullptr || OutServerPS == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, owner input component or player state"));
		return false;
	}
	return true;
}

void FCadenceOwnerInputPositionSpec::RunHeldReleaseThenDisengage(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceInputSubsystem* CadenceInput = nullptr;
	UCadenceTestOwnerInputComponent* Server = nullptr;
	const APlayerState* ServerPS = nullptr;
	if (!FindServerSide(CadenceInput, Server, ServerPS))
	{
		return;
	}
	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceSubsystem* Cadence = ServerWorld->GetSubsystem<UCadenceSubsystem>();
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	enum class EPhase : uint8
	{
		Press,
		Release,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	int64 PressStep = 0;
	int32 RaisesBefore = 0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &PressStep, &RaisesBefore](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			auto Send = [CadenceInput, Server, ServerPS, Action, &bAccepted](ETriggerEvent Event, const FVector& Value, int64 Step, float Fraction)
			{
				FVerseReplicatedInputEntry Input;
				Input.InputValue = Value;
				Input.TriggerEvent = Event;
				Input.ServerFrame = static_cast<int32>(Step);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(Fraction);
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			};
			if (Phase == EPhase::Press)
			{
				PressStep = DrainedStep + 2;
				Send(ETriggerEvent::Started, PointerPosition, PressStep, 0.5f);
				Send(ETriggerEvent::Triggered, PointerPosition, PressStep, 0.5f);
				Phase = EPhase::Release;
			}
			else if (Phase == EPhase::Release && DrainedStep >= PressStep + 2 && DrainedFraction <= 0.7)
			{
				/** Past the drain in a step already applied: held, and already forwarded to the other clients. */
				RaisesBefore = Server->ServerRaises.Num();
				Send(ETriggerEvent::Completed, FVector::ZeroVector, DrainedStep, static_cast<float>(DrainedFraction + 0.5 * (1.0 - DrainedFraction)));
				Phase = EPhase::Done;
			}
		});
	for (int32 Tick = 0; Tick < 400 && Phase != EPhase::Done; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the press and the held release within 400 ticks"), Phase == EPhase::Done && Cadence != nullptr))
	{
		return;
	}
	auto NumEndedSince = [Server](int32 From)
	{
		int32 Num = 0;
		for (int32 Index = From; Index < Server->ServerRaises.Num(); ++Index)
		{
			Num += (Server->ServerRaises[Index].Event == ETriggerEvent::Completed || Server->ServerRaises[Index].Event == ETriggerEvent::Canceled) ? 1 : 0;
		}
		return Num;
	};
	TestTrue(TEXT("Cadence took the press and the release to schedule"), bAccepted);
	const int32 EndedHeld = NumEndedSince(RaisesBefore);
	TestEqual(TEXT("the release, stamped past the frame's drain, is held"), EndedHeld, 0);
	Cadence->Disengage();
	const int32 EndedAtDisengage = NumEndedSince(RaisesBefore);
	Fixture.Tick(30);
	const int32 EndedAfter = NumEndedSince(RaisesBefore);
	AddInfo(FString::Printf(TEXT("OWNERDISENGAGE|%s|Completed raised: %d while held, %d at the disengage, %d after 30 more ticks"), FFrameTimes::Name(Mode), EndedHeld, EndedAtDisengage, EndedAfter));
	TestEqual(TEXT("the held release is raised when Cadence disengages before its instant: the other clients were already sent it"), EndedAtDisengage, 1);
	TestEqual(TEXT("and is not raised again"), EndedAfter, 1);
}

void FCadenceOwnerInputPositionSpec::RunDisengageInsideWeightedRaise(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceInputSubsystem* CadenceInput = nullptr;
	UCadenceTestOwnerInputComponent* Server = nullptr;
	const APlayerState* ServerPS = nullptr;
	if (!FindServerSide(CadenceInput, Server, ServerPS))
	{
		return;
	}
	UWorld* ServerWorld = Fixture.ServerContext.World;
	UCadenceSubsystem* Cadence = ServerWorld->GetSubsystem<UCadenceSubsystem>();
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	if (!TestNotNull(TEXT("the server has a Cadence subsystem"), Cadence))
	{
		return;
	}

	bool bAccepted = true;
	bool bPressed = false;
	int64 LastHeldStep = 0;
	int32 NumWeightedRaises = 0;
	int32 RaisesAtDisengage = INDEX_NONE;
	/** The listener: the first weighted raise of the held level ends the engagement from inside itself. */
	Server->OnServerRaise = [Cadence, Server, &NumWeightedRaises, &RaisesAtDisengage](const FCadenceTestOwnerInputRaise& Raise)
	{
		if (Raise.Kind == ECadenceOwnerInputRaiseKind::WeightedMean && ++NumWeightedRaises == 3 && RaisesAtDisengage == INDEX_NONE)
		{
			Cadence->Disengage();
			RaisesAtDisengage = Server->ServerRaises.Num();
		}
	};
	ON_SCOPE_EXIT
	{
		Server->OnServerRaise = nullptr;
	};

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &bAccepted, &bPressed, &LastHeldStep, &RaisesAtDisengage](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || RaisesAtDisengage != INDEX_NONE || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			auto Send = [CadenceInput, Server, ServerPS, Action, &bAccepted](ETriggerEvent Event, const FVector& Value, int64 Step, float Fraction)
			{
				FVerseReplicatedInputEntry Input;
				Input.InputValue = Value;
				Input.TriggerEvent = Event;
				Input.ServerFrame = static_cast<int32>(Step);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(Fraction);
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			};
			if (!bPressed)
			{
				LastHeldStep = DrainedStep + 2;
				Send(ETriggerEvent::Started, PointerPosition, LastHeldStep, 0.5f);
				Send(ETriggerEvent::Triggered, PointerPosition, LastHeldStep, 0.5f);
				bPressed = true;
			}
			else if (DrainedStep + 2 > LastHeldStep)
			{
				/** The owner goes on holding and moves: every step's frame is a level change the server weighs. */
				LastHeldStep = DrainedStep + 2;
				Send(ETriggerEvent::Triggered, PointerPosition * (0.5 + 0.1 * static_cast<double>(LastHeldStep % 5)), LastHeldStep, 0.5f);
			}
		});
	for (int32 Tick = 0; Tick < 400 && RaisesAtDisengage == INDEX_NONE; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
	if (!TestTrue(TEXT("a listener disengaged Cadence from inside the third weighted raise of the held level within 400 ticks"), RaisesAtDisengage != INDEX_NONE))
	{
		return;
	}
	Fixture.Tick(30);
	AddInfo(FString::Printf(TEXT("OWNERDISENGAGEINRAISE|%s|%d weighted raise(s) before the disengage, %d raise(s) at it, %d after 30 more ticks"), FFrameTimes::Name(Mode), NumWeightedRaises, RaisesAtDisengage, Server->ServerRaises.Num()));
	TestTrue(TEXT("Cadence took the press and the level changes to schedule"), bAccepted);
	TestEqual(TEXT("the frame-end level of the frame the listener ended is not raised into the engagement that is over"), Server->ServerRaises.Num(), RaisesAtDisengage);
}

void FCadenceOwnerInputPositionSpec::RunHeldRepressInOneFrame(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceInputSubsystem* CadenceInput = nullptr;
	UCadenceTestOwnerInputComponent* Server = nullptr;
	const APlayerState* ServerPS = nullptr;
	if (!FindServerSide(CadenceInput, Server, ServerPS))
	{
		return;
	}
	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
	/** How long the owner says the first activation lasted when it releases; the new press of the same frame says 0. */
	static constexpr float ReleasedAfterSeconds = 0.75f;

	enum class EPhase : uint8
	{
		Press,
		Repress,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	int64 PressStep = 0;
	int64 LastHeldStep = 0;
	int32 RaisesBefore = 0;
	int32 RaisesAfter = 0;
	int32 FramesAfter = 0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &PressStep, &LastHeldStep, &RaisesBefore, &RaisesAfter, &FramesAfter](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			auto Send = [CadenceInput, Server, ServerPS, Action, &bAccepted](ETriggerEvent Event, const FVector& Value, int64 Step, float Fraction, float ElapsedTime = 0.0f)
			{
				FVerseReplicatedInputEntry Input;
				Input.InputValue = Value;
				Input.TriggerEvent = Event;
				Input.ElapsedTime = ElapsedTime;
				Input.ServerFrame = static_cast<int32>(Step);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(Fraction);
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			};
			if (Phase == EPhase::Press)
			{
				PressStep = DrainedStep + 2;
				Send(ETriggerEvent::Started, PointerPosition, PressStep, 0.5f);
				Send(ETriggerEvent::Triggered, PointerPosition, PressStep, 0.5f);
				Phase = EPhase::Repress;
			}
			else if (Phase == EPhase::Repress)
			{
				if (DrainedStep < PressStep + 2 || DrainedFraction > 0.7)
				{
					return;
				}
				/** One client frame, one stamp past the drain: the release, then the new press. */
				const float Fraction = static_cast<float>(DrainedFraction + 0.5 * (1.0 - DrainedFraction));
				RaisesBefore = Server->ServerRaises.Num();
				Send(ETriggerEvent::Completed, FVector::ZeroVector, DrainedStep, Fraction, ReleasedAfterSeconds);
				Send(ETriggerEvent::Started, PointerPosition, DrainedStep, Fraction);
				Send(ETriggerEvent::Triggered, PointerPosition, DrainedStep, Fraction);
				RaisesAfter = Server->ServerRaises.Num();
				LastHeldStep = DrainedStep;
				Phase = EPhase::Done;
			}
			else
			{
				/** The owner goes on holding. */
				if (DrainedStep + 2 > LastHeldStep)
				{
					LastHeldStep = DrainedStep + 2;
					Send(ETriggerEvent::Triggered, PointerPosition, LastHeldStep, 0.5f);
				}
				++FramesAfter;
			}
		});
	for (int32 Tick = 0; Tick < 400 && FramesAfter < 8; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the press, then the release and the new press of one client frame, within 400 ticks"), Phase == EPhase::Done && FramesAfter >= 8))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	FString Sequence;
	int32 EndIndex = INDEX_NONE;
	float EndElapsed = -1.0f;
	int32 StartIndex = INDEX_NONE;
	int32 NumEnded = 0;
	int32 NumLevelRaisesAfterStart = 0;
	int32 NumOffLevel = 0;
	for (int32 Index = RaisesAfter; Index < Raises.Num(); ++Index)
	{
		const FCadenceTestOwnerInputRaise& Raise = Raises[Index];
		Sequence += FString::Printf(TEXT(" %s(%s %d+%.3f, %.2f)"), EventName(Raise.Event), KindName(Raise), Raise.ServerFrame, Raise.StepFraction, Raise.Value.X / PointerPosition.X);
		if (Raise.Event == ETriggerEvent::Completed || Raise.Event == ETriggerEvent::Canceled)
		{
			++NumEnded;
			EndElapsed = (EndIndex == INDEX_NONE) ? Raise.ElapsedTime : EndElapsed;
			EndIndex = (EndIndex == INDEX_NONE) ? Index : EndIndex;
		}
		else if (Raise.Event == ETriggerEvent::Started)
		{
			StartIndex = (StartIndex == INDEX_NONE) ? Index : StartIndex;
		}
		else if (Raise.Event == ETriggerEvent::Triggered && StartIndex != INDEX_NONE)
		{
			++NumLevelRaisesAfterStart;
			NumOffLevel += Raise.Value.Equals(PointerPosition, PositionTolerance) ? 0 : 1;
		}
	}
	AddInfo(FString::Printf(TEXT("OWNERHELDREPRESS|%s|raises %d -> %d|ends %d, level raises after the new press %d, off the position %d|after:%s"), FFrameTimes::Name(Mode), RaisesBefore, RaisesAfter, NumEnded, NumLevelRaisesAfterStart, NumOffLevel, *Sequence.Left(900)));

	TestTrue(TEXT("Cadence took the press, the release and the new press to schedule"), bAccepted);
	TestEqual(TEXT("the frame, stamped past the drain, is held"), RaisesAfter, RaisesBefore);
	if (TestTrue(FString::Printf(TEXT("the release's end and the new press's Started are both raised (%s)"), *Sequence.Left(400)), EndIndex != INDEX_NONE && StartIndex != INDEX_NONE))
	{
		TestTrue(FString::Printf(TEXT("the release's end comes before the new press's Started (%s)"), *Sequence.Left(400)), EndIndex < StartIndex);
	}
	TestEqual(FString::Printf(TEXT("the first activation ends once and nothing ends the new one (%s)"), *Sequence.Left(400)), NumEnded, 1);
	TestTrue(FString::Printf(TEXT("the release is raised with the time its own activation lasted, %.2f s, not the new press's (raised with %.2f s)"), ReleasedAfterSeconds, EndElapsed), FMath::IsNearlyEqual(EndElapsed, ReleasedAfterSeconds, 0.01f));
	TestTrue(FString::Printf(TEXT("the frames after raise the new press's level (%s)"), *Sequence.Left(400)), NumLevelRaisesAfterStart > 0);
	TestEqual(FString::Printf(TEXT("the level the new press left is raised whole by the frames after it (%s)"), *Sequence.Left(600)), NumOffLevel, 0);
}

void FCadenceOwnerInputPositionSpec::RunRepressInOneStep(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceInputSubsystem* CadenceInput = nullptr;
	UCadenceTestOwnerInputComponent* Server = nullptr;
	const APlayerState* ServerPS = nullptr;
	if (!FindServerSide(CadenceInput, Server, ServerPS))
	{
		return;
	}
	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	enum class EPhase : uint8
	{
		Press,
		ReleaseThenPress,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	int64 PressStep = 0;
	int64 RepressStep = 0;
	float RepressFraction = 0.0f;
	int32 RaisesBefore = 0;
	int32 FramesAfter = 0;
	/** The owner goes on holding: one frame for each later step, stamped ahead of the server as the press was. */
	int64 LastHeldStep = 0;
	static constexpr int32 NumFramesAfter = 6;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &PressStep, &RepressStep, &RepressFraction, &RaisesBefore, &FramesAfter, &LastHeldStep](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			auto Send = [CadenceInput, Server, ServerPS, Action, &bAccepted](ETriggerEvent Event, const FVector& Value, int64 Step, float Fraction)
			{
				FVerseReplicatedInputEntry Input;
				Input.InputValue = Value;
				Input.TriggerEvent = Event;
				Input.ServerFrame = static_cast<int32>(Step);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(Fraction);
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				return Input.GetStepFraction();
			};
			if (Phase == EPhase::Press)
			{
				PressStep = DrainedStep + 2;
				Send(ETriggerEvent::Started, PointerPosition, PressStep, 0.5f);
				Send(ETriggerEvent::Triggered, PointerPosition, PressStep, 0.5f);
				Phase = EPhase::ReleaseThenPress;
			}
			else if (Phase == EPhase::ReleaseThenPress)
			{
				if (DrainedStep < PressStep + 2)
				{
					return;
				}
				/** Both in one step ahead of the server, so the step's entry holds them as two parts of one mask. */
				RepressStep = DrainedStep + 2;
				RaisesBefore = Server->ServerRaises.Num();
				Send(ETriggerEvent::Completed, FVector::ZeroVector, RepressStep, 0.3f);
				RepressFraction = Send(ETriggerEvent::Started, PointerPosition, RepressStep, 0.6f);
				Send(ETriggerEvent::Triggered, PointerPosition, RepressStep, 0.6f);
				LastHeldStep = RepressStep;
				Phase = EPhase::Done;
			}
			else
			{
				if (DrainedStep + 2 > LastHeldStep)
				{
					LastHeldStep = DrainedStep + 2;
					Send(ETriggerEvent::Triggered, PointerPosition, LastHeldStep, 0.5f);
				}
				FramesAfter += (DrainedStep > RepressStep) ? 1 : 0;
			}
		});
	for (int32 Tick = 0; Tick < 400 && FramesAfter < NumFramesAfter; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the press, then the release and the new press of one step, within 400 ticks"), Phase == EPhase::Done && FramesAfter >= NumFramesAfter))
	{
		return;
	}
	/** The frame that drained past the new press raised it; every later frame starts from the level it left. */
	const double RepressInstant = static_cast<double>(RepressStep) + static_cast<double>(RepressFraction);
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	double PressFrameDrained = -1.0;
	int32 NumLevelRaises = 0;
	int32 NumOffLevel = 0;
	FString Sequence;
	for (int32 Index = RaisesBefore; Index < Raises.Num(); ++Index)
	{
		const FCadenceTestOwnerInputRaise& Raise = Raises[Index];
		Sequence += FString::Printf(TEXT(" %s(%s %d+%.3f at %.3f, %.2f)"), EventName(Raise.Event), KindName(Raise), Raise.ServerFrame, Raise.StepFraction, Raise.DrainedInstant, Raise.Value.X / PointerPosition.X);
		if (!Raise.bScheduled || Raise.DrainedInstant <= RepressInstant)
		{
			continue;
		}
		PressFrameDrained = (PressFrameDrained < 0.0) ? Raise.DrainedInstant : PressFrameDrained;
		if (Raise.DrainedInstant > PressFrameDrained && Raise.Event == ETriggerEvent::Triggered)
		{
			++NumLevelRaises;
			NumOffLevel += Raise.Value.Equals(PointerPosition, PositionTolerance) ? 0 : 1;
		}
	}
	AddInfo(FString::Printf(TEXT("OWNERREPRESS|%s|release for %lld+0.300, press for %lld+%.3f|level raises after the press's frame %d, off the position %d|after:%s"), FFrameTimes::Name(Mode), RepressStep, RepressStep, RepressFraction, NumLevelRaises, NumOffLevel, *Sequence.Left(900)));

	TestTrue(TEXT("Cadence took the press, the release and the new press to schedule"), bAccepted);
	TestTrue(FString::Printf(TEXT("the frames after the new press's raise the level it left (%s)"), *Sequence.Left(400)), NumLevelRaises > 0);
	TestEqual(FString::Printf(TEXT("a level pressed again in the step of its release is raised whole by every frame after the press's (%s)"), *Sequence.Left(600)), NumOffLevel, 0);
}

void FCadenceOwnerInputPositionSpec::RunHeldPressStampedBeforeRelease(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceInputSubsystem* CadenceInput = nullptr;
	UCadenceTestOwnerInputComponent* Server = nullptr;
	const APlayerState* ServerPS = nullptr;
	if (!FindServerSide(CadenceInput, Server, ServerPS))
	{
		return;
	}
	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	enum class EPhase : uint8
	{
		Press,
		ReleaseThenPress,
		Done,
	};
	EPhase Phase = EPhase::Press;
	bool bAccepted = true;
	int64 PressStep = 0;
	int32 HeldStep = INDEX_NONE;
	float ReleaseFraction = 0.0f;
	float PressStampFraction = 0.0f;
	int32 RaisesBefore = 0;
	int32 RaisesAfter = 0;
	int32 FramesAfter = 0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &PressStep, &HeldStep, &ReleaseFraction, &PressStampFraction, &RaisesBefore, &RaisesAfter, &FramesAfter](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			auto Send = [CadenceInput, Server, ServerPS, Action, &bAccepted](ETriggerEvent Event, const FVector& Value, int64 Step, float Fraction)
			{
				FVerseReplicatedInputEntry Input;
				Input.InputValue = Value;
				Input.TriggerEvent = Event;
				Input.ServerFrame = static_cast<int32>(Step);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(Fraction);
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				return Input.GetStepFraction();
			};
			if (Phase == EPhase::Press)
			{
				/** A press stamped ahead of the server, held down from here on. */
				PressStep = DrainedStep + 2;
				Send(ETriggerEvent::Started, PointerPosition, PressStep, 0.5f);
				Send(ETriggerEvent::Triggered, PointerPosition, PressStep, 0.5f);
				Phase = EPhase::ReleaseThenPress;
			}
			else if (Phase == EPhase::ReleaseThenPress)
			{
				if (DrainedStep < PressStep + 2 || DrainedFraction > 0.7)
				{
					return;
				}
				/** Both past the drain, the new press second and stamped before the release, as a later client frame is when its fraction starts over in the step it is held to. */
				const double Room = 1.0 - DrainedFraction;
				HeldStep = static_cast<int32>(DrainedStep);
				RaisesBefore = Server->ServerRaises.Num();
				ReleaseFraction = Send(ETriggerEvent::Completed, FVector::ZeroVector, DrainedStep, static_cast<float>(DrainedFraction + 2.0 * Room / 3.0));
				PressStampFraction = Send(ETriggerEvent::Started, PointerPosition, DrainedStep, static_cast<float>(DrainedFraction + Room / 3.0));
				Send(ETriggerEvent::Triggered, PointerPosition, DrainedStep, static_cast<float>(DrainedFraction + Room / 3.0));
				RaisesAfter = Server->ServerRaises.Num();
				Phase = EPhase::Done;
			}
			else
			{
				++FramesAfter;
			}
		});
	for (int32 Tick = 0; Tick < 400 && FramesAfter < 8; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the press, then the release and the press stamped before it, within 400 ticks"), Phase == EPhase::Done && FramesAfter >= 8))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	FString Sequence;
	int32 EndIndex = INDEX_NONE;
	int32 StartIndex = INDEX_NONE;
	int32 TriggerIndex = INDEX_NONE;
	int32 NumEnded = 0;
	int32 NumStarted = 0;
	for (int32 Index = RaisesAfter; Index < Raises.Num(); ++Index)
	{
		const ETriggerEvent Event = Raises[Index].Event;
		Sequence += FString::Printf(TEXT(" %s(%s %d+%.3f)"), EventName(Event), KindName(Raises[Index]), Raises[Index].ServerFrame, Raises[Index].StepFraction);
		if (Event == ETriggerEvent::Completed || Event == ETriggerEvent::Canceled)
		{
			++NumEnded;
			EndIndex = (EndIndex == INDEX_NONE) ? Index : EndIndex;
		}
		else if (Event == ETriggerEvent::Started)
		{
			++NumStarted;
			StartIndex = (StartIndex == INDEX_NONE) ? Index : StartIndex;
		}
		else if (Event == ETriggerEvent::Triggered && StartIndex != INDEX_NONE && TriggerIndex == INDEX_NONE)
		{
			TriggerIndex = Index;
		}
	}
	AddInfo(FString::Printf(TEXT("OWNERPRESSBEFORERELEASE|%s|release for %d+%.3f, press stamped %d+%.3f|raises %d -> %d|after:%s"), FFrameTimes::Name(Mode), HeldStep, ReleaseFraction, HeldStep, PressStampFraction, RaisesBefore, RaisesAfter, *Sequence.Left(600)));

	TestTrue(TEXT("Cadence took the press, the release and the new press to schedule"), bAccepted);
	TestEqual(TEXT("neither the release nor the new press is raised in the frame they arrive in"), RaisesAfter, RaisesBefore);
	if (TestTrue(FString::Printf(TEXT("the release and both events of the new press are raised (%s)"), *Sequence.Left(400)), EndIndex != INDEX_NONE && StartIndex != INDEX_NONE && TriggerIndex != INDEX_NONE))
	{
		const FCadenceTestOwnerInputRaise& Started = Raises[StartIndex];
		const FCadenceTestOwnerInputRaise& Triggered = Raises[TriggerIndex];
		TestTrue(FString::Printf(TEXT("the new press is raised after the release before it, though it was stamped earlier (%s)"), *Sequence.Left(400)), StartIndex > EndIndex);
		TestTrue(FString::Printf(TEXT("the new press is raised for an instant after the release's, by a frame drained past it (%s)"), *Sequence.Left(400)),
			(Started.ServerFrame > HeldStep || (Started.ServerFrame == HeldStep && Started.StepFraction > ReleaseFraction)) && Started.DrainedInstant > static_cast<double>(Started.ServerFrame) + static_cast<double>(Started.StepFraction));
		TestTrue(FString::Printf(TEXT("the new press's two events, one client frame, are raised for one instant (%s)"), *Sequence.Left(400)), Triggered.ServerFrame == Started.ServerFrame && Triggered.StepFraction == Started.StepFraction);
	}
	TestTrue(FString::Printf(TEXT("the first press ends once and the new one starts once and stands (%s)"), *Sequence.Left(400)), NumEnded == 1 && NumStarted == 1);
}

void FCadenceOwnerInputPositionSpec::RunClickAfterTap(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	UCadenceInputSubsystem* CadenceInput = nullptr;
	UCadenceTestOwnerInputComponent* Server = nullptr;
	const APlayerState* ServerPS = nullptr;
	if (!FindServerSide(CadenceInput, Server, ServerPS))
	{
		return;
	}
	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();

	enum class EPhase : uint8
	{
		Tap,
		Click,
		Done,
	};
	EPhase Phase = EPhase::Tap;
	bool bAccepted = true;
	int64 TapStep = 0;
	int64 ClickStep = 0;
	float ClickReleaseFraction = 0.0f;
	int32 RaisesAtClick = 0;
	/** Whether the first frame to raise anything of the click had drained past its release as well: the case the click's two parts are raised together in. */
	bool bClickRaiseSeen = false;
	bool bRaisedTogether = false;
	int32 FramesAfter = 0;

	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[ServerWorld, CadenceInput, Server, ServerPS, Action, &Phase, &bAccepted, &TapStep, &ClickStep, &ClickReleaseFraction, &RaisesAtClick, &bClickRaiseSeen, &bRaisedTogether, &FramesAfter](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			auto Send = [CadenceInput, Server, ServerPS, Action, &bAccepted](ETriggerEvent Event, const FVector& Value, int64 Step, float Fraction)
			{
				FVerseReplicatedInputEntry Input;
				Input.InputValue = Value;
				Input.TriggerEvent = Event;
				Input.ServerFrame = static_cast<int32>(Step);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(Fraction);
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				return Input.GetStepFraction();
			};
			if (Phase == EPhase::Tap)
			{
				/** Press and release in one client frame, one stamp, ahead of the server. */
				TapStep = DrainedStep + 2;
				Send(ETriggerEvent::Started, PointerPosition, TapStep, 0.5f);
				Send(ETriggerEvent::Triggered, PointerPosition, TapStep, 0.5f);
				Send(ETriggerEvent::Completed, FVector::ZeroVector, TapStep, 0.5f);
				Phase = EPhase::Click;
			}
			else if (Phase == EPhase::Click)
			{
				if (DrainedStep < TapStep + 2)
				{
					return;
				}
				/** A click of two client frames close together, ahead of the server: one server frame raises both when it covers them. */
				ClickStep = DrainedStep + 2;
				RaisesAtClick = Server->ServerRaises.Num();
				Send(ETriggerEvent::Started, PointerPosition, ClickStep, 0.30f);
				Send(ETriggerEvent::Triggered, PointerPosition, ClickStep, 0.30f);
				ClickReleaseFraction = Send(ETriggerEvent::Completed, FVector::ZeroVector, ClickStep, 0.32f);
				Phase = EPhase::Done;
			}
			else
			{
				if (!bClickRaiseSeen && Server->ServerRaises.Num() > RaisesAtClick)
				{
					bClickRaiseSeen = true;
					bRaisedTogether = static_cast<double>(DrainedStep) + DrainedFraction > static_cast<double>(ClickStep) + static_cast<double>(ClickReleaseFraction);
				}
				FramesAfter += (DrainedStep > ClickStep + 1) ? 1 : 0;
			}
		});
	for (int32 Tick = 0; Tick < 400 && FramesAfter < 4; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

	if (!TestTrue(TEXT("the server was handed the tap and the click, and ran past the click, within 400 ticks"), Phase == EPhase::Done && FramesAfter >= 4))
	{
		return;
	}
	const TConstArrayView<FCadenceTestOwnerInputRaise> Raises(Server->ServerRaises);
	FString Sequence;
	int32 StartIndex = INDEX_NONE;
	int32 TriggerIndex = INDEX_NONE;
	int32 EndIndex = INDEX_NONE;
	int32 NumEnded = 0;
	for (int32 Index = RaisesAtClick; Index < Raises.Num(); ++Index)
	{
		const ETriggerEvent Event = Raises[Index].Event;
		Sequence += FString::Printf(TEXT(" %s(%s)"), EventName(Event), KindName(Raises[Index]));
		StartIndex = (StartIndex == INDEX_NONE && Event == ETriggerEvent::Started) ? Index : StartIndex;
		TriggerIndex = (TriggerIndex == INDEX_NONE && StartIndex != INDEX_NONE && Event == ETriggerEvent::Triggered) ? Index : TriggerIndex;
		if (Event == ETriggerEvent::Completed || Event == ETriggerEvent::Canceled)
		{
			++NumEnded;
			EndIndex = Index;
		}
	}
	AddInfo(FString::Printf(TEXT("OWNERCLICKAFTERTAP|%s|click for step %lld, its parts raised by one frame: %s|click raises:%s"), FFrameTimes::Name(Mode), ClickStep, bRaisedTogether ? TEXT("yes") : TEXT("no"), *Sequence.Left(400)));

	TestTrue(TEXT("Cadence took the tap and the click to schedule"), bAccepted);
	TestTrue(TEXT("one server frame raised both parts of the click, where a tap's end could be taken for a press"), bRaisedTogether);
	TestTrue(FString::Printf(TEXT("the click after a tap raises its Started (%s)"), *Sequence.Left(400)), StartIndex != INDEX_NONE);
	TestTrue(FString::Printf(TEXT("the click after a tap raises its Triggered after its Started (%s)"), *Sequence.Left(400)), TriggerIndex != INDEX_NONE);
	TestTrue(FString::Printf(TEXT("the click ends once, after it started (%s)"), *Sequence.Left(400)), NumEnded == 1 && StartIndex != INDEX_NONE && EndIndex > StartIndex);
}

void FCadenceOwnerInputPositionSpec::CheckObserverEvents(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputPositionSpec;

	int32 NumStarted = 0;
	int32 NumTriggered = 0;
	int32 NumCompleted = 0;
	int32 NumOffStarted = 0;
	int32 NumOffTriggered = 0;
	int32 NumOutOfOrder = 0;
	bool bDownThere = false;
	FString Sequence;
	TArray<FString> Examples;
	for (const FObserverEvent& Observed : ObserverEvents)
	{
		NumStarted += Observed.Event == ETriggerEvent::Started ? 1 : 0;
		NumTriggered += Observed.Event == ETriggerEvent::Triggered ? 1 : 0;
		NumCompleted += Observed.Event == ETriggerEvent::Completed ? 1 : 0;
		if (Observed.Event == ETriggerEvent::Started)
		{
			NumOutOfOrder += bDownThere ? 1 : 0;
			bDownThere = true;
		}
		else if (Observed.Event == ETriggerEvent::Completed || Observed.Event == ETriggerEvent::Canceled)
		{
			NumOutOfOrder += bDownThere ? 0 : 1;
			bDownThere = false;
		}
		else if (Observed.Event == ETriggerEvent::Triggered)
		{
			NumOutOfOrder += bDownThere ? 0 : 1;
		}
		const TCHAR* Letter = Observed.Event == ETriggerEvent::Started ? TEXT("S") : Observed.Event == ETriggerEvent::Triggered ? TEXT("T") : Observed.Event == ETriggerEvent::Completed ? TEXT("C.") : TEXT("?");
		Sequence += (Observed.Event != ETriggerEvent::Completed && Observed.Value.IsNearlyZero()) ? FString(Letter).ToLower() : FString(Letter);
		const bool bCarriesPosition = Observed.Event == ETriggerEvent::Started || Observed.Event == ETriggerEvent::Triggered || Observed.Event == ETriggerEvent::Ongoing;
		if (bCarriesPosition && !Observed.Value.Equals(PointerPosition, PositionTolerance))
		{
			NumOffStarted += Observed.Event == ETriggerEvent::Started ? 1 : 0;
			NumOffTriggered += Observed.Event == ETriggerEvent::Triggered ? 1 : 0;
			if (Examples.Num() < 6)
			{
				Examples.Add(FString::Printf(TEXT("%s at (%.2f, %.2f), %.2f of the position"), EventName(Observed.Event), Observed.Value.X, Observed.Value.Y, Observed.Value.X / PointerPosition.X));
			}
		}
	}

	AddInfo(FString::Printf(TEXT("OBSERVERPOSITION|%s|clicks %d|observer events %d|Started %d, Triggered %d, Completed %d|off-position Started %d, Triggered %d|out of order %d"),
		FFrameTimes::Name(Mode), NumClicks, ObserverEvents.Num(), NumStarted, NumTriggered, NumCompleted, NumOffStarted, NumOffTriggered, NumOutOfOrder));

	/** Values only: which events another client is given per click is not what this covers (the counts and the order are in the line above). */
	TestTrue(TEXT("the observer's listeners were given the pointer action with a position"), NumStarted + NumTriggered > 0);
	TestEqual(FString::Printf(TEXT("the observer is given no Started with a value other than the pointer position (%s)"), *FString::Join(Examples, TEXT("; "))), NumOffStarted, 0);
	TestEqual(FString::Printf(TEXT("the observer is given no Triggered with a value other than the pointer position (%s)"), *FString::Join(Examples, TEXT("; "))), NumOffTriggered, 0);
}

void FCadenceOwnerInputPositionSpec::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		if (UCadenceInputSubsystem* Observer = ObserverCadenceInput.Get())
		{
			Observer->OnClientRemoteInputFired.Remove(ObserverHandle);
		}
		ObserverHandle.Reset();
		ObserverCadenceInput.Reset();
		ObserverEvents.Reset();
		Fixture.BeforeFastClientFrame = nullptr;
		ServerInput.Reset();
		ClientInput.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
		GapFrames = DefaultGapFrames;
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));

		/** A position action is listed in cadence.Input.PerPartActions, so the server raises each part of it and never a mean with zero. */
		It(*(TEXT("the server raises a pressed pointer's position as the owner raised it when the action is in cadence.Input.PerPartActions") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			/** The weighting on, whatever the machine's config says: the listed action is what keeps it off this input. */
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), *UCadenceTestOwnerInputComponent::GetPointerAction()->GetName());
			RunClicks(Mode);
			CheckServerRaises(Mode);
		});

		/** Another client raises the owner's input for its own copy of the player: it is given the position too, not a mean with zero. */
		It(*(TEXT("another client is given a pressed pointer's position as the owner raised it") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode, /*bWithObserver*/ true))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), *UCadenceTestOwnerInputComponent::GetPointerAction()->GetName());
			RunClicks(Mode);
			CheckServerRaises(Mode);
			CheckObserverEvents(Mode);
		});

		/** The control: per-part raises carry the position, so a failure above is the weighting and not the spec's own input. */
		It(*(TEXT("with cadence.VariableFrame.SubStepWeightLevels 0 the server raises a pressed pointer's position as the owner raised it") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
			RunClicks(Mode);
			CheckServerRaises(Mode);
		});

		/** A step is applied in the frame that starts it, so an input for a later instant of it can still arrive in time: it waits for that instant. */
		It(*(TEXT("the server holds an owner's input stamped past its frame's end to that instant") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			/** The path under test on, whatever the machine's config says; per-part raises, so a part is told from a whole raise by its kind alone. */
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
			RunHeldPress(Mode);
		});

		/** A release raised at once ends the level the weighting holds, so the next press is a fresh one. */
		It(*(TEXT("with weighted levels a press held to its instant after a release raised at once carries its own position") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			/** The pointer action weighted as a level. */
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Input.MaxHeldForwardFrames"), 8);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunHeldPressAfterLateRelease(Mode);
		});

		/** The end edge a weighted release leaves for after the step is not lost to an input raised at once inside that frame. */
		It(*(TEXT("with weighted levels a press raised at once in the frame of a release comes after the release's end edge") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunLatePressInReleaseFrame(Mode);
		});

		/** A level that lapsed on the server comes back with the owner's next frame, at that frame's instant, though the frame itself changes nothing. */
		It(*(TEXT("the server resumes a lapsed level with the owner's next frame, held to that frame's instant") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
			/** The shipped limit, whatever the machine's config says: the lapse is what the case starts from. */
			Fixture.CVars.SetInt(TEXT("cadence.Input.MaxHeldForwardFrames"), 8);
			RunHeldLevelAfterLapse(Mode);
		});

		/** Two held frames of one step keep their own events: the second activation is not given the first one's end. */
		It(*(TEXT("the server raises a held release and a held press of one step each with its own events, in order") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
			RunHeldReleaseThenPress(Mode);
		});

		/** The weighting takes a frame's parts as one mean with one mask: parts on both sides of an end are raised one by one instead. */
		It(*(TEXT("with weighted levels a held release and a held press of one step are raised in order, the release's end first") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunHeldReleaseThenPress(Mode);
		});

		/** An input held to its instant was forwarded on arrival: a disengage before the instant raises it rather than dropping it. */
		It(*(TEXT("the server raises an owner's held input when Cadence disengages before its instant") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
			RunHeldReleaseThenDisengage(Mode);
		});

		/** One part with both edges is a tap when the end came last, and a release with a new press when it came first: the events arrived in that order. */
		It(*(TEXT("with weighted levels a release and a new press of one held client frame are raised in order and the press stands") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Input.MaxHeldForwardFrames"), 8);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunHeldRepressInOneFrame(Mode);
		});

		/** A listener that ends the engagement from inside a weighted raise: the level entry the raise was made for goes with the disengage, and the frame is not written back into it. */
		It(*(TEXT("with weighted levels a listener that disengages Cadence inside a frame's weighted raise leaves nothing raised after it") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Input.MaxHeldForwardFrames"), 8);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunDisengageInsideWeightedRaise(Mode);
		});

		/** A step's last part carries the step's end edge even when it is the new press: the level it left is still held. */
		It(*(TEXT("with weighted levels a level pressed again in the step of its release is held by the frames after it") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Input.MaxHeldForwardFrames"), 8);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunRepressInOneStep(Mode);
		});

		/** A later frame stamped earlier in its step, which a tick offset that moved back leaves, keeps its place after the frame before it. */
		It(*(TEXT("the server raises a held press after the release before it when the press is stamped earlier") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 0);
			RunHeldPressStampedBeforeRelease(Mode);
		});

		/** A tap that ended is no press for a later release to end as a tap. */
		It(*(TEXT("with weighted levels a click after a one-frame tap keeps its Started and Triggered") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.PerPartActions exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.PerPartActions"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepWeightLevels"), 1);
			Fixture.CVars.SetString(TEXT("cadence.Input.PerPartActions"), TEXT(""));
			RunClickAfterTap(Mode);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
