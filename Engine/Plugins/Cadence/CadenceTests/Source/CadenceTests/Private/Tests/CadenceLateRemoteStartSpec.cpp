// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceInputReplicatedInputEntry.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::LateRemoteStartSpec
{
	/** How far each Started of the button moves the pawn, so the starts an observer raised are read off its state. */
	static constexpr double StepCm = 100.0;
	static constexpr int32 NumPresses = 8;
	/** Where in its step each press in turn is stamped: early in the step the step's first frame on the observer begins past the press. */
	static constexpr float PressFractions[] = { 0.5f, 0.02f, 0.25f, 0.9f };
	/** How many steps behind the frame it arrives in a press is stamped: before every frame a resim queued from a frame's own slot runs again. */
	static constexpr int64 PressStepsLate = 16;
	/** The frames a press is given: the release after the first, the later resim after the second, the rest longer than a press is late so the next press is not stamped before this release. */
	static constexpr int32 ReleaseAfterFrames = 8;
	static constexpr int32 LaterResimAfterFrames = 4;
	static constexpr int32 FramesPerPress = 80;
	/** A quick second press: the first one's release two steps after it began, the second press four steps and four frames after the first, each as late as the first. */
	static constexpr int32 FirstReleaseAfterFrames = 2;
	static constexpr int32 FirstReleaseStepsAfter = 2;
	static constexpr int32 SecondPressAfterFrames = 4;
	static constexpr int32 SecondPressStepsAfter = 4;

	/** The resim the observer queues beside a late start, as a state correction of what the player drives does. */
	enum class EResim : uint8
	{
		None,
		/** In the frame the start arrives, from before the start's own frame. */
		OverThePress,
		/** Some frames after the start arrived, from a frame between the start's own and the one it arrived in. */
		Later,
	};

	/** What the observer's pawn shows for each press. */
	enum class EExpect : uint8
	{
		Once,
		Lost,
	};

	static const TCHAR* ResimName(EResim Resim)
	{
		return Resim == EResim::None ? TEXT("no other resim") : Resim == EResim::OverThePress ? TEXT("resim over the press") : TEXT("later resim past the press");
	}
}

/** Another player's forwarded start that arrives after its frame ran is raised once on an observer, at its own frame, and stays raised: a resim over that frame does not make it two, one that rewinds to a later frame does not lose it. */
BEGIN_DEFINE_SPEC(FCadenceLateRemoteStartSpec, "Cadence.Tests.Input.LateRemoteStart", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<ACadenceTestPawn> ProxyPawn;
	FDelegateHandle PreActorTick;
	UE::Cadence::Tests::Private::LateRemoteStartSpec::EResim Resim = UE::Cadence::Tests::Private::LateRemoteStartSpec::EResim::None;
	bool bPressDue = false;
	bool bReleaseDue = false;
	bool bLaterResimDue = false;
	/** The press's Triggered, forwarded a frame after its Started for the same step, when the case has one. */
	bool bTriggeredFollows = false;
	bool bTriggeredDue = false;
	/** The two events of the press change places: the Triggered arrives first and the Started a frame after it. */
	bool bStartedArrivesLast = false;
	/** A second press inside the frames whose records the first press's level made the observer forget, after the first one's late release. */
	bool bSecondPressFollows = false;
	bool bFirstReleaseDue = false;
	bool bSecondPressDue = false;
	int32 PressServerFrame = INDEX_NONE;
	float PressFraction = 0.5f;
	uint64 ArrivalFrame = 0;
	uint64 NextSendIndex = 0;
	int32 NumAccepted = 0;
	int32 NumResimsQueued = 0;
	/** The button's Started as the observer's listeners were given it, by the pass that raised it. */
	TWeakObjectPtr<UCadenceInputSubsystem> ObserverCadenceInput;
	FDelegateHandle RemoteInputFired;
	int32 NumForwardStarts = 0;
	int32 NumResimStarts = 0;
	int32 NumForwardTriggers = 0;
	int32 NumResimTriggers = 0;

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Inside the observer's tick, where a forward of the frame is handed to Cadence: the press for a step the forward pass ran a while ago, the resim of the case, or the release. */
	void InjectOnObserver();
	/** Presses and releases NumPresses times and judges, after every frame, how many steps the observer's pawn has moved for the presses made. */
	void RunPresses(UE::Cadence::Tests::FFrameTimes::EMode Mode, UE::Cadence::Tests::Private::LateRemoteStartSpec::EResim InResim, UE::Cadence::Tests::Private::LateRemoteStartSpec::EExpect Expect);
END_DEFINE_SPEC(FCadenceLateRemoteStartSpec)

bool FCadenceLateRemoteStartSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::LateRemoteStartSpec;

	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	ACadenceTestPawn::NextParams.ButtonStartStep = StepCm;
	/** No server state reaches the observer's copy, so its position is what the observer's own raises made it. */
	ACadenceTestPawn::NextParams.bPushToProxies = false;
	Fixture.LagFrames = 2;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	Options.bConnectObserver = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server, the owner and the observer within 300 ticks"));
		return false;
	}

	const bool bProxy = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Proxy = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, static_cast<uint32>(Fixture.ObserverId)) : nullptr;
		ProxyPawn = Proxy;
		const APlayerController* ObserverPC = Fixture.ObserverContext.World ? Fixture.ObserverContext.World->GetFirstPlayerController() : nullptr;
		return Proxy != nullptr && Proxy->IsEnrolled() && Proxy->GetLocalRole() == ROLE_SimulatedProxy && Proxy->GetPlayerState() != nullptr
			&& ObserverPC != nullptr && ObserverPC->GetNetworkPhysicsTickOffsetAssigned();
	}, 300);
	if (!bProxy)
	{
		AddError(TEXT("No enrolled copy of the first client's pawn on the observer, with a tick offset, within 300 ticks"));
		return false;
	}

	ObserverCadenceInput = Fixture.ObserverContext.World->GetSubsystem<UCadenceInputSubsystem>();
	if (!ObserverCadenceInput.IsValid())
	{
		AddError(TEXT("The observer has no Cadence input subsystem"));
		return false;
	}
	/** A listener, as the Verse input module is one on a client: the listener path runs beside the sinks. */
	RemoteInputFired = ObserverCadenceInput->OnClientRemoteInputFired.AddLambda(
		[this](const APlayerState& SourcePS, const UInputAction* Action, ETriggerEvent Event, const FCadenceInputEntry& Entry, uint64 LocalFrame, bool bResim)
		{
			if (Action == ACadenceTestPawn::GetButtonAction() && Event == ETriggerEvent::Started)
			{
				NumForwardStarts += bResim ? 0 : 1;
				NumResimStarts += bResim ? 1 : 0;
			}
			else if (Action == ACadenceTestPawn::GetButtonAction() && Event == ETriggerEvent::Triggered)
			{
				NumForwardTriggers += bResim ? 0 : 1;
				NumResimTriggers += bResim ? 1 : 0;
			}
		});

	/** The paths under test on, whatever the machine's config says; the cases that test the switch off turn it off. */
	Fixture.CVars.SetInt(TEXT("cadence.Input.ResimOnRemoteMispredict"), 1);
	Fixture.CVars.SetInt(TEXT("cadence.Input.ResimOnLatePress"), 1);
	/** A resim reaches the head in the frame it is queued in, whatever pass the run is; the case for a resim cut into slices turns them on. */
	Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), 0);
	/** The leads settle, and the observer's history grows past the steps a press is stamped back, before anything is injected. */
	Fixture.Tick(120);
	return true;
}

void FCadenceLateRemoteStartSpec::InjectOnObserver()
{
	using namespace UE::Cadence::Tests::Private::LateRemoteStartSpec;

	UWorld* World = Fixture.ObserverContext.World;
	const ACadenceTestPawn* Proxy = ProxyPawn.Get();
	const APlayerState* Owner = Proxy ? Proxy->GetPlayerState() : nullptr;
	UCadenceInputSubsystem* CadenceInput = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const int64 Step = static_cast<int64>(UCadenceSubsystem::GetCadenceServerFrameNumber(World));
	if ((!bPressDue && !bReleaseDue && !bLaterResimDue && !bTriggeredDue && !bFirstReleaseDue && !bSecondPressDue) || Owner == nullptr || CadenceInput == nullptr || StateCache == nullptr || Step < PressStepsLate + 3)
	{
		return;
	}

	if (bLaterResimDue)
	{
		/** From before the frame the press arrived in, and well after the press's own: the rewind lands between the two. */
		bLaterResimDue = false;
		NumResimsQueued += StateCache->QueueResimForDriver(Owner, ArrivalFrame - FMath::Min<uint64>(ArrivalFrame, 2)) > 0 ? 1 : 0;
		return;
	}

	const UInputAction* Action = ACadenceTestPawn::GetButtonAction();
	FVerseReplicatedInputEntry Input;
	Input.SendIndex = ++NextSendIndex;
	if (bTriggeredDue)
	{
		/** The same step and instant as the Started the frame before, as the two events of one press are stamped. */
		bTriggeredDue = false;
		Input.InputValue = FVector(1.0, 0.0, 0.0);
		Input.ServerFrame = PressServerFrame;
		Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(PressFraction);
		Input.TriggerEvent = bStartedArrivesLast ? ETriggerEvent::Started : ETriggerEvent::Triggered;
		CadenceInput->ScheduleRemoteInput(*Owner, *Action, Input);
		return;
	}
	if (bFirstReleaseDue)
	{
		/** As late as the press it ends. */
		bFirstReleaseDue = false;
		Input.ServerFrame = PressServerFrame + FirstReleaseStepsAfter;
		Input.TriggerEvent = ETriggerEvent::Completed;
		CadenceInput->ScheduleRemoteInput(*Owner, *Action, Input);
		return;
	}
	if (bSecondPressDue)
	{
		/** After the first press's release and before the step the observer is at: a frame the forward pass ran and has no record of any more. */
		bSecondPressDue = false;
		Input.InputValue = FVector(1.0, 0.0, 0.0);
		Input.ServerFrame = PressServerFrame + SecondPressStepsAfter;
		Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(PressFraction);
		Input.TriggerEvent = ETriggerEvent::Started;
		PressServerFrame = Input.ServerFrame;
		bTriggeredDue = bTriggeredFollows;
		NumAccepted += CadenceInput->ScheduleRemoteInput(*Owner, *Action, Input) ? 1 : 0;
		return;
	}
	if (bReleaseDue)
	{
		/** Ahead of the forward pass, so it is raised in time and queues no resim of its own. */
		bReleaseDue = false;
		Input.ServerFrame = static_cast<int32>(Step + 2);
		Input.TriggerEvent = ETriggerEvent::Completed;
		CadenceInput->ScheduleRemoteInput(*Owner, *Action, Input);
		return;
	}

	/** A step the forward pass ran a while ago and predicted nothing for. */
	bPressDue = false;
	ArrivalFrame = UCadenceSubsystem::GetCadenceFrameNumber(World);
	Input.InputValue = FVector(1.0, 0.0, 0.0);
	Input.ServerFrame = static_cast<int32>(Step - PressStepsLate);
	Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(PressFraction);
	Input.TriggerEvent = bStartedArrivesLast ? ETriggerEvent::Triggered : ETriggerEvent::Started;
	PressServerFrame = Input.ServerFrame;
	bTriggeredDue = bTriggeredFollows;
	NumAccepted += CadenceInput->ScheduleRemoteInput(*Owner, *Action, Input) ? 1 : 0;

	uint64 ResimFrame = 0;
	if (Resim == EResim::OverThePress && StateCache->MapServerFrameToLocal(UCadenceSubsystem::EncodeStamp(Step - PressStepsLate - 1, 0.0), ResimFrame, /*bAtOrBefore*/ true))
	{
		NumResimsQueued += StateCache->QueueResimForDriver(Owner, ResimFrame) > 0 ? 1 : 0;
	}
}

void FCadenceLateRemoteStartSpec::RunPresses(UE::Cadence::Tests::FFrameTimes::EMode Mode, UE::Cadence::Tests::Private::LateRemoteStartSpec::EResim InResim, UE::Cadence::Tests::Private::LateRemoteStartSpec::EExpect Expect)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::LateRemoteStartSpec;

	const ACadenceTestPawn* Proxy = ProxyPawn.Get();
	if (Proxy == nullptr)
	{
		AddError(TEXT("The observer has no copy of the first client's pawn"));
		return;
	}
	Resim = InResim;
	bPressDue = false;
	bReleaseDue = false;
	bLaterResimDue = false;
	bTriggeredDue = false;
	bFirstReleaseDue = false;
	bSecondPressDue = false;
	NumForwardTriggers = 0;
	NumResimTriggers = 0;
	NumAccepted = 0;
	NumResimsQueued = 0;
	NumForwardStarts = 0;
	NumResimStarts = 0;
	const double StartX = Proxy->GetActorLocation().X;

	PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda([this](UWorld* World, ELevelTick, float)
	{
		if (World == Fixture.ObserverContext.World)
		{
			InjectOnObserver();
		}
	});
	/** Judged after every frame: a start raised twice, or lost, may stand for a few frames only. */
	FString MovedAtEnd;
	int32 MostStartsOver = 0;
	int32 NumPressesShort = 0;
	int32 NumPressesLost = 0;
	int32 MostStartsUnder = 0;
	const int32 StartsPerPress = bSecondPressFollows ? 2 : 1;
	for (int32 Press = 0; Press < NumPresses; ++Press)
	{
		PressFraction = PressFractions[Press % UE_ARRAY_COUNT(PressFractions)];
		bPressDue = true;
		for (int32 Frame = 0; Frame < FramesPerPress; ++Frame)
		{
			bLaterResimDue |= InResim == EResim::Later && Frame == LaterResimAfterFrames;
			bFirstReleaseDue |= bSecondPressFollows && Frame == FirstReleaseAfterFrames;
			bSecondPressDue |= bSecondPressFollows && Frame == SecondPressAfterFrames;
			bReleaseDue |= Frame == ReleaseAfterFrames;
			Fixture.Tick(1);
			const double Moved = ProxyPawn.IsValid() ? ProxyPawn->GetActorLocation().X - StartX : 0.0;
			/** The starts made so far, and whether the newest of them has had the frames a start is given to show. */
			const bool bSecondMade = bSecondPressFollows && Frame >= SecondPressAfterFrames;
			const int32 StartsMade = StartsPerPress * Press + (bSecondMade ? 2 : 1);
			const bool bNewestIsDue = Frame >= (bSecondMade ? SecondPressAfterFrames : 0) + LaterResimAfterFrames - 1;
			MostStartsOver = FMath::Max(MostStartsOver, FMath::RoundToInt32(Moved / StepCm) - StartsMade);
			NumPressesShort += (Frame == LaterResimAfterFrames - 1 && Moved < StepCm * StartsMade - 0.01) ? 1 : 0;
			MostStartsUnder = FMath::Max(MostStartsUnder, bNewestIsDue ? StartsMade - FMath::RoundToInt32(Moved / StepCm) : 0);
			if (Frame == FramesPerPress - 1)
			{
				MovedAtEnd += FString::Printf(TEXT("%s%.0f"), Press > 0 ? TEXT(", ") : TEXT(""), Moved);
				NumPressesLost += Moved < StepCm * StartsMade - 0.01 ? 1 : 0;
			}
		}
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
	PreActorTick.Reset();

	AddInfo(FString::Printf(TEXT("LATEREMOTESTART|%s|%s|presses %d, accepted %d, other resims queued %d|Started raised by forward frames %d, by resims %d|cm moved at the end of each press: %s|most starts over the presses made %d|not there after %d frames %d|lost by the end %d"),
		FFrameTimes::Name(Mode), bSecondPressFollows ? TEXT("quick second press") : bStartedArrivesLast ? TEXT("Started after its Triggered") : ResimName(InResim), NumPresses * StartsPerPress, NumAccepted, NumResimsQueued, NumForwardStarts, NumResimStarts, *MovedAtEnd, MostStartsOver, LaterResimAfterFrames, NumPressesShort, NumPressesLost));

	TestEqual(TEXT("the observer's Cadence took every press"), NumAccepted, NumPresses * StartsPerPress);
	if (InResim != EResim::None)
	{
		TestEqual(TEXT("the case's resim of what the player drives was queued for every press"), NumResimsQueued, NumPresses);
	}
	if (Expect != EExpect::Lost)
	{
		TestEqual(FString::Printf(TEXT("every press had moved the observer's pawn %.0f cm within %d frames of arriving"), StepCm, LaterResimAfterFrames), NumPressesShort, 0);
	}
	if (Expect == EExpect::Lost)
	{
		TestEqual(TEXT("with the switch off a forward frame raised every press before it was lost"), NumForwardStarts, NumPresses);
		TestTrue(FString::Printf(TEXT("with the switch off the later resim took a press back (at the end of each press: %s)"), *MovedAtEnd), NumPressesLost > 0);
		return;
	}
	TestEqual(FString::Printf(TEXT("after no frame had the observer's pawn moved for more starts than presses were made (at the end of each press: %s)"), *MovedAtEnd), MostStartsOver, 0);
	TestEqual(FString::Printf(TEXT("no press was lost again once raised (at the end of each press: %s)"), *MovedAtEnd), NumPressesLost, 0);
	TestEqual(TEXT("after no frame past its arrival was a press missing from the observer's pawn"), MostStartsUnder, 0);
	/** Raised at its own frame by a resim: no forward frame raises it as well, which is what made it two and what a later rewind lost. */
	TestTrue(FString::Printf(TEXT("a resim raised the Started of every press (%d raised by resims)"), NumResimStarts), NumResimStarts >= NumPresses * StartsPerPress);
	TestEqual(TEXT("no forward frame raised a late Started"), NumForwardStarts, 0);
	if (bTriggeredFollows)
	{
		/** The level of the press is judged against the frame's record as it was before the start's resim, so it too queues a resim from its frame. */
		TestTrue(FString::Printf(TEXT("a resim raised the Triggered of every press (%d raised by resims)"), NumResimTriggers), NumResimTriggers >= NumPresses * StartsPerPress);
		TestEqual(TEXT("no forward frame raised a late Triggered"), NumForwardTriggers, 0);
	}
}

void FCadenceLateRemoteStartSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::LateRemoteStartSpec;

	AfterEach([this]()
	{
		if (PreActorTick.IsValid())
		{
			FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
			PreActorTick.Reset();
		}
		if (RemoteInputFired.IsValid() && ObserverCadenceInput.IsValid())
		{
			ObserverCadenceInput->OnClientRemoteInputFired.Remove(RemoteInputFired);
		}
		RemoteInputFired.Reset();
		ObserverCadenceInput.Reset();
		bTriggeredFollows = false;
		bStartedArrivesLast = false;
		bSecondPressFollows = false;
		ProxyPawn.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));

		It(*(TEXT("a late start is raised once, by the resim it queues from its own frame") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				RunPresses(Mode, EResim::None, EExpect::Once);
			}
		});

		It(*(TEXT("a late start is raised once when a correction queues a resim over its frame as it arrives") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				RunPresses(Mode, EResim::OverThePress, EExpect::Once);
			}
		});

		It(*(TEXT("a late start stays raised when a later resim rewinds to a frame between its own and the one it arrived in") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				RunPresses(Mode, EResim::Later, EExpect::Once);
			}
		});

		It(*(TEXT("a late press whose Triggered arrives a frame after its Started has both raised by resims from its frame") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				bTriggeredFollows = true;
				RunPresses(Mode, EResim::None, EExpect::Once);
			}
		});

		It(*(TEXT("a late press whose Started arrives a frame after its Triggered has both raised by resims from its frame") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				bTriggeredFollows = true;
				bStartedArrivesLast = true;
				RunPresses(Mode, EResim::None, EExpect::Once);
			}
		});

		It(*(TEXT("a second late press in the frames the first one's level made the observer forget is raised by a resim too") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				bTriggeredFollows = true;
				bSecondPressFollows = true;
				RunPresses(Mode, EResim::None, EExpect::Once);
			}
		});

		It(*(TEXT("a late start whose resim is cut into two slices is raised once") + Suffix), [this, Mode]()
		{
			if (SetUpWorlds(Mode))
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), 1);
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 2);
				RunPresses(Mode, EResim::None, EExpect::Once);
			}
		});

		/** The switch: off, the start is carried to the next forward frame, as it was before. */
		It(*(TEXT("with cadence.Input.ResimOnLatePress 0 a late start with a resim over its frame leaves the carry and is raised once") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.ResimOnLatePress exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.ResimOnLatePress"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.Input.ResimOnLatePress"), 0);
			RunPresses(Mode, EResim::OverThePress, EExpect::Once);
		});

		It(*(TEXT("with cadence.Input.ResimOnLatePress 0 a late start is lost to a later resim that rewinds past its frame") + Suffix), [this, Mode]()
		{
			if (!TestNotNull(TEXT("cadence.Input.ResimOnLatePress exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.ResimOnLatePress"))) || !SetUpWorlds(Mode))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.Input.ResimOnLatePress"), 0);
			RunPresses(Mode, EResim::Later, EExpect::Lost);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
