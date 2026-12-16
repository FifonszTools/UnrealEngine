// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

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
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include <limits>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::OwnerInputBoundsSpec
{
	static const FVector PointerPosition(25.40, 14.29, 0.0);
	/** How far ahead of the server's drained step an on-time press is stamped. */
	static constexpr int64 StepsAhead = 2;
	static constexpr float PressFraction = 0.5f;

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

/** A player's own input that the server cannot schedule as it was sent still meets the server's bounds and still reaches the server's listeners: an action the per-player ring cap leaves without a ring, and an entry that carries no server frame. */
BEGIN_DEFINE_SPEC(FCadenceOwnerInputBoundsSpec, "Cadence.Tests.Input.OwnerBounds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<UCadenceTestOwnerInputComponent> ServerInput;

	/** What the server raised for the pointer action. */
	struct FPointerRaises
	{
		int32 NumStarted = 0;
		int32 NumTriggered = 0;
		double StartedDrainedInstant = -1.0;
		double LargestAxis = 0.0;
		FString Sequence;
	};

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	bool FindServerSide(UCadenceInputSubsystem*& OutCadenceInput, UCadenceTestOwnerInputComponent*& OutServer, const APlayerState*& OutServerPS);
	/** Runs Body once inside a server frame that has drained its sub-step input, with the step it drained to, then runs the server four frames past the step an on-time press of that frame is stamped for. */
	bool RunInServerFrame(TFunctionRef<void(int64)> Body, int64& OutDrainedStep);
	/** Gives the player one more action than the cap has rings for, each with an idle entry at Frame; OutActions keeps them alive. */
	void FillRings(UCadenceInputSubsystem& CadenceInput, int32 PlayerId, int64 Frame, TArray<TStrongObjectPtr<UInputAction>>& OutActions);
	FPointerRaises ReadPointerRaises() const;
END_DEFINE_SPEC(FCadenceOwnerInputBoundsSpec)

bool FCadenceOwnerInputBoundsSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode)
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
		const APlayerController* ClientPC = Fixture.ClientContext.World ? Fixture.ClientContext.World->GetFirstPlayerController() : nullptr;
		const APlayerState* ServerPS = ServerPC ? ServerPC->PlayerState.Get() : nullptr;
		ServerInput = ServerPS ? ServerPS->FindComponentByClass<UCadenceTestOwnerInputComponent>() : nullptr;
		return ServerInput.IsValid() && ClientPC != nullptr && ClientPC->GetNetworkPhysicsTickOffsetAssigned();
	}, 300);
	if (!bReady)
	{
		AddError(TEXT("No owner input component on the server, with a tick offset on the client, within 300 ticks"));
		return false;
	}

	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.SubStepInput"), 1);
	Fixture.Tick(30);
	return true;
}

bool FCadenceOwnerInputBoundsSpec::FindServerSide(UCadenceInputSubsystem*& OutCadenceInput, UCadenceTestOwnerInputComponent*& OutServer, const APlayerState*& OutServerPS)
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

bool FCadenceOwnerInputBoundsSpec::RunInServerFrame(TFunctionRef<void(int64)> Body, int64& OutDrainedStep)
{
	using namespace UE::Cadence::Tests::Private::OwnerInputBoundsSpec;

	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	if (CadenceInput == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem"));
		return false;
	}

	/** What the hook below runs and counts, shared with it. */
	struct FRunState
	{
		bool bRan = false;
		int32 FramesAfter = 0;
		int64 RanInStep = 0;
	};
	const TSharedRef<FRunState> State = MakeShared<FRunState>();
	const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
		[State, ServerWorld, CadenceInput, Body](UWorld* World, ELevelTick, float)
		{
			int64 DrainedStep = 0;
			double DrainedFraction = 0.0;
			if (World != ServerWorld || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
			{
				return;
			}
			if (State->bRan)
			{
				State->FramesAfter += (DrainedStep > State->RanInStep + StepsAhead + 1) ? 1 : 0;
				return;
			}
			State->RanInStep = DrainedStep;
			Body(DrainedStep);
			State->bRan = true;
		});
	for (int32 Tick = 0; Tick < 400 && State->FramesAfter < 4; ++Tick)
	{
		Fixture.Tick(1);
	}
	FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);
	OutDrainedStep = State->RanInStep;
	return TestTrue(TEXT("the server ran a frame with a drained instant and four frames past the press's step within 400 ticks"), State->bRan && State->FramesAfter >= 4);
}

void FCadenceOwnerInputBoundsSpec::FillRings(UCadenceInputSubsystem& CadenceInput, int32 PlayerId, int64 Frame, TArray<TStrongObjectPtr<UInputAction>>& OutActions)
{
	for (int32 Index = 0; Index <= UE::Cadence::MaxInputActionsPerSource; ++Index)
	{
		OutActions.Emplace(NewObject<UInputAction>(GetTransientPackage()));
		CadenceInput.IngestEntry(PlayerId, static_cast<uint64>(Frame), OutActions.Last().Get(), FCadenceInputEntry());
	}
}

FCadenceOwnerInputBoundsSpec::FPointerRaises FCadenceOwnerInputBoundsSpec::ReadPointerRaises() const
{
	FPointerRaises Result;
	const UCadenceTestOwnerInputComponent* Server = ServerInput.Get();
	if (Server == nullptr)
	{
		return Result;
	}
	for (const FCadenceTestOwnerInputRaise& Raise : Server->ServerRaises)
	{
		if (Raise.Action.Get() != UCadenceTestOwnerInputComponent::GetPointerAction())
		{
			continue;
		}
		if (Raise.Event == ETriggerEvent::Started)
		{
			++Result.NumStarted;
			Result.StartedDrainedInstant = Raise.DrainedInstant;
		}
		Result.NumTriggered += Raise.Event == ETriggerEvent::Triggered ? 1 : 0;
		Result.LargestAxis = FMath::Max(Result.LargestAxis, Raise.Value.GetAbsMax());
		Result.Sequence += FString::Printf(TEXT(" %s(step %d, drained %.3f, %s)"), UE::Cadence::Tests::Private::OwnerInputBoundsSpec::EventName(Raise.Event), Raise.ServerFrame, Raise.DrainedInstant, *Raise.Value.ToCompactString());
	}
	return Result;
}

void FCadenceOwnerInputBoundsSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::OwnerInputBoundsSpec;

	AfterEach([this]()
	{
		ServerInput.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));

		It(*(TEXT("the server raises an on-time press of an action the ring cap leaves without a ring") + Suffix), [this, Mode]()
		{
			UCadenceInputSubsystem* CadenceInput = nullptr;
			UCadenceTestOwnerInputComponent* Server = nullptr;
			const APlayerState* ServerPS = nullptr;
			if (!SetUpWorlds(Mode) || !FindServerSide(CadenceInput, Server, ServerPS))
			{
				return;
			}
			AddExpectedMessagePlain(TEXT("Input ring refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
			TArray<TStrongObjectPtr<UInputAction>> Others;
			bool bAccepted = false;
			int64 DrainedStep = 0;
			const bool bRan = RunInServerFrame([this, CadenceInput, Server, ServerPS, Action, &Others, &bAccepted](int64 Step)
			{
				FillRings(*CadenceInput, ServerPS->GetPlayerId(), Step + StepsAhead, Others);
				FVerseReplicatedInputEntry Input;
				Input.ServerFrame = static_cast<int32>(Step + StepsAhead);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(PressFraction);
				Input.InputValue = PointerPosition;
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			}, DrainedStep);
			if (!bRan)
			{
				return;
			}
			const FPointerRaises Raises = ReadPointerRaises();
			AddInfo(FString::Printf(TEXT("OWNERNORING|%s|press for step %lld|raises:%s"), FFrameTimes::Name(Mode), DrainedStep + StepsAhead, *Raises.Sequence.Left(400)));
			TestTrue(TEXT("Cadence took the press to schedule"), bAccepted);
			TestEqual(FString::Printf(TEXT("the server's listeners get the press's Started once (%s)"), *Raises.Sequence.Left(400)), Raises.NumStarted, 1);
			TestTrue(FString::Printf(TEXT("and its Triggered (%s)"), *Raises.Sequence.Left(400)), Raises.NumTriggered >= 1);
		});

		It(*(TEXT("a player's first input, stamped for a step the server already ran, is raised at once") + Suffix), [this, Mode]()
		{
			UCadenceInputSubsystem* CadenceInput = nullptr;
			UCadenceTestOwnerInputComponent* Server = nullptr;
			const APlayerState* ServerPS = nullptr;
			if (!SetUpWorlds(Mode) || !FindServerSide(CadenceInput, Server, ServerPS))
			{
				return;
			}
			const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
			bool bAccepted = false;
			int64 DrainedStep = 0;
			const bool bRan = RunInServerFrame([CadenceInput, Server, ServerPS, Action, &bAccepted](int64 Step)
			{
				FVerseReplicatedInputEntry Input;
				Input.ServerFrame = static_cast<int32>(Step - 1);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(PressFraction);
				Input.InputValue = PointerPosition;
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			}, DrainedStep);
			if (!bRan)
			{
				return;
			}
			const FPointerRaises Raises = ReadPointerRaises();
			AddInfo(FString::Printf(TEXT("OWNERFIRSTLATE|%s|press for step %lld, sent in step %lld|raises:%s"), FFrameTimes::Name(Mode), DrainedStep - 1, DrainedStep, *Raises.Sequence.Left(400)));
			TestTrue(TEXT("Cadence took the press to schedule"), bAccepted);
			TestEqual(FString::Printf(TEXT("the server's listeners get the press's Started once (%s)"), *Raises.Sequence.Left(400)), Raises.NumStarted, 1);
			TestTrue(FString::Printf(TEXT("in the frame it arrived in (%s)"), *Raises.Sequence.Left(400)), Raises.StartedDrainedInstant >= 0.0 && Raises.StartedDrainedInstant < static_cast<double>(DrainedStep + 1));
		});

		It(*(TEXT("an action that no longer exists gives its ring to a live one") + Suffix), [this, Mode]()
		{
			UCadenceInputSubsystem* CadenceInput = nullptr;
			UCadenceTestOwnerInputComponent* Server = nullptr;
			const APlayerState* ServerPS = nullptr;
			if (!SetUpWorlds(Mode) || !FindServerSide(CadenceInput, Server, ServerPS))
			{
				return;
			}
			AddExpectedMessagePlain(TEXT("Input ring refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
			TArray<TStrongObjectPtr<UInputAction>> Others;
			int64 FilledStep = 0;
			if (!RunInServerFrame([this, CadenceInput, ServerPS, &Others](int64 Step) { FillRings(*CadenceInput, ServerPS->GetPlayerId(), Step + StepsAhead, Others); }, FilledStep))
			{
				return;
			}
			Others.Reset();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			bool bAccepted = false;
			int64 DrainedStep = 0;
			const bool bRan = RunInServerFrame([CadenceInput, Server, ServerPS, Action, &bAccepted](int64 Step)
			{
				FVerseReplicatedInputEntry Input;
				Input.ServerFrame = static_cast<int32>(Step + StepsAhead);
				Input.ServerFrameFraction = FVerseReplicatedInputEntry::EncodeStepFraction(PressFraction);
				Input.InputValue = PointerPosition;
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			}, DrainedStep);
			if (!bRan)
			{
				return;
			}
			const FPointerRaises Raises = ReadPointerRaises();
			const double PressInstant = static_cast<double>(DrainedStep + StepsAhead);
			AddInfo(FString::Printf(TEXT("OWNERDEADRINGS|%s|press for step %lld|raises:%s"), FFrameTimes::Name(Mode), DrainedStep + StepsAhead, *Raises.Sequence.Left(400)));
			TestTrue(TEXT("Cadence took the press to schedule"), bAccepted);
			TestEqual(FString::Printf(TEXT("the server's listeners get the press's Started once (%s)"), *Raises.Sequence.Left(400)), Raises.NumStarted, 1);
			TestTrue(FString::Printf(TEXT("from its ring, by a frame that reached its step, not at arrival (%s)"), *Raises.Sequence.Left(400)), Raises.StartedDrainedInstant >= PressInstant);
		});

		It(*(TEXT("an owner's input with no server frame meets the server's bounds") + Suffix), [this, Mode]()
		{
			UCadenceInputSubsystem* CadenceInput = nullptr;
			UCadenceTestOwnerInputComponent* Server = nullptr;
			const APlayerState* ServerPS = nullptr;
			const IConsoleVariable* MaxAxisCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.MaxAxisMagnitude"));
			if (!TestNotNull(TEXT("cadence.Input.MaxAxisMagnitude exists"), MaxAxisCVar) || !SetUpWorlds(Mode) || !FindServerSide(CadenceInput, Server, ServerPS))
			{
				return;
			}
			const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
			const double MaxAxis = MaxAxisCVar->GetFloat();
			bool bAccepted = false;
			int64 DrainedStep = 0;
			const bool bRan = RunInServerFrame([CadenceInput, Server, ServerPS, Action, MaxAxis, &bAccepted](int64 Step)
			{
				FVerseReplicatedInputEntry Input;
				Input.ServerFrame = INDEX_NONE;
				Input.InputValue = FVector(MaxAxis * 1000.0, MaxAxis * 1000.0, 0.0);
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
				Input.TriggerEvent = ETriggerEvent::Triggered;
				bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			}, DrainedStep);
			if (!bRan)
			{
				return;
			}
			const FPointerRaises Raises = ReadPointerRaises();
			AddInfo(FString::Printf(TEXT("OWNERUNSTAMPED|%s|sent in step %lld|raises:%s"), FFrameTimes::Name(Mode), DrainedStep, *Raises.Sequence.Left(400)));
			TestTrue(TEXT("Cadence took the unstamped press to bound and raise"), bAccepted);
			TestEqual(FString::Printf(TEXT("the server's listeners get the press's Started once (%s)"), *Raises.Sequence.Left(400)), Raises.NumStarted, 1);
			TestTrue(FString::Printf(TEXT("with its axes held at cadence.Input.MaxAxisMagnitude %.1f, not past it and not dropped (largest %.1f)"), MaxAxis, Raises.LargestAxis), FMath::IsNearlyEqual(Raises.LargestAxis, MaxAxis, 1.0));
		});

		It(*(TEXT("an owner's input with no server frame and a value that is not finite is not raised") + Suffix), [this, Mode]()
		{
			UCadenceInputSubsystem* CadenceInput = nullptr;
			UCadenceTestOwnerInputComponent* Server = nullptr;
			const APlayerState* ServerPS = nullptr;
			if (!SetUpWorlds(Mode) || !FindServerSide(CadenceInput, Server, ServerPS))
			{
				return;
			}
			const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
			bool bAccepted = false;
			int64 DrainedStep = 0;
			const bool bRan = RunInServerFrame([CadenceInput, Server, ServerPS, Action, &bAccepted](int64 Step)
			{
				FVerseReplicatedInputEntry Input;
				Input.ServerFrame = INDEX_NONE;
				/** Set by member: FVector's constructor reports a value that is not finite in builds with NaN diagnostics. */
				Input.InputValue = FVector::ZeroVector;
				Input.InputValue.X = std::numeric_limits<double>::infinity();
				Input.TriggerEvent = ETriggerEvent::Started;
				bAccepted = CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, Input, *Server);
			}, DrainedStep);
			if (!bRan)
			{
				return;
			}
			const FPointerRaises Raises = ReadPointerRaises();
			TestTrue(TEXT("Cadence took the unstamped press, so the component does not raise it as sent"), bAccepted);
			TestEqual(FString::Printf(TEXT("the server's listeners get nothing of it (%s)"), *Raises.Sequence.Left(400)), Raises.NumStarted + Raises.NumTriggered, 0);
		});
	}

	/** Fixed frame times only: the prediction of a frame's end needs every frame to add the same share of a step. */
	It(*FString::Printf(TEXT("an event stamped in the byte the frame's end fell in is raised after the part queued before it (%s)"), FFrameTimes::Name(FFrameTimes::EMode::Fixed)), [this]()
	{
		const FFrameTimes::EMode Mode = FFrameTimes::EMode::Fixed;
		UCadenceInputSubsystem* CadenceInput = nullptr;
		UCadenceTestOwnerInputComponent* Server = nullptr;
		const APlayerState* ServerPS = nullptr;
		if (!SetUpWorlds(Mode) || !FindServerSide(CadenceInput, Server, ServerPS))
		{
			return;
		}
		const UInputAction* Action = UCadenceTestOwnerInputComponent::GetPointerAction();
		UWorld* ServerWorld = Fixture.ServerContext.World;

		/** A frame's end is reported floored to a byte of a step. Where it truly lies is narrowed frame by frame from those floors, since each frame adds a known share of a step; the press is then stamped for the byte the next end will fall in, and the release follows a frame later with the same stamp, as a later event of the same client frame. */
		enum class EPhase : uint8 { Observe, Press, Release, Done };
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ServerWorld);
		const double Byte = 1.0 / 256.0;
		/** What the hook below narrows, sends and counts, shared with it. */
		struct FEndByteState
		{
			EPhase Phase = EPhase::Observe;
			double EndLow = 0.0;
			double EndHigh = -1.0;
			FVerseReplicatedInputEntry Input;
			bool bAccepted = true;
			bool bEndFellInPressByte = false;
			int32 FramesAfter = 0;
		};
		const TSharedRef<FEndByteState> State = MakeShared<FEndByteState>();
		State->Input.InputValue = PointerPosition;
		const FDelegateHandle PreActorTick = FWorldDelegates::OnWorldPreActorTick.AddLambda(
			[this, State, ServerWorld, CadenceInput, Server, ServerPS, Action, StepSeconds, Byte](UWorld* World, ELevelTick, float)
			{
				int64 DrainedStep = 0;
				double DrainedFraction = 0.0;
				if (World != ServerWorld || StepSeconds <= 0.0 || !CadenceInput->GetSubStepDrainedInstant(DrainedStep, DrainedFraction))
				{
					return;
				}
				const double Floored = static_cast<double>(DrainedStep) + FMath::FloorToDouble(DrainedFraction * 256.0) * Byte;
				const double Advance = static_cast<double>(Fixture.LastFrameSet.Server) / StepSeconds;
				const double Low = FMath::Max(State->EndLow + Advance, Floored);
				const double High = FMath::Min(State->EndHigh + Advance, Floored + Byte);
				const bool bConsistent = State->EndHigh >= 0.0 && Low < High;
				State->EndLow = bConsistent ? Low : Floored;
				State->EndHigh = bConsistent ? High : Floored + Byte;
				if (State->Phase == EPhase::Observe)
				{
					const double NextLow = State->EndLow + Advance;
					const double NextStep = FMath::FloorToDouble(NextLow);
					const double LowBytes = (NextLow - NextStep) * 256.0;
					const double HighBytes = (State->EndHigh + Advance - NextStep) * 256.0;
					/** Only an end known to a fifth of a byte and well inside one: at a byte's edge it could fall either side of it. */
					if (HighBytes - LowBytes < 0.2 && FMath::FloorToDouble(LowBytes) == FMath::FloorToDouble(HighBytes) && FMath::Frac(LowBytes) > 0.2 && FMath::Frac(HighBytes) < 0.8)
					{
						State->Input.ServerFrame = static_cast<int32>(NextStep);
						State->Input.ServerFrameFraction = static_cast<uint8>(FMath::FloorToInt32(LowBytes));
						State->Input.TriggerEvent = ETriggerEvent::Started;
						State->bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, State->Input, *Server);
						State->Input.TriggerEvent = ETriggerEvent::Triggered;
						State->bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, State->Input, *Server);
						State->Phase = EPhase::Press;
					}
				}
				else if (State->Phase == EPhase::Press)
				{
					State->bEndFellInPressByte = DrainedStep == State->Input.ServerFrame && FMath::FloorToInt32(DrainedFraction * 256.0) == State->Input.ServerFrameFraction;
					State->Input.InputValue = FVector::ZeroVector;
					State->Input.TriggerEvent = ETriggerEvent::Completed;
					State->bAccepted &= CadenceInput->ScheduleOwnerInput(*ServerPS, *Action, State->Input, *Server);
					State->Phase = EPhase::Release;
				}
				else if (State->Phase == EPhase::Release)
				{
					State->FramesAfter += 1;
				}
			});
		for (int32 Tick = 0; Tick < 1500 && State->FramesAfter < 6; ++Tick)
		{
			Fixture.Tick(1);
		}
		FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTick);

		int32 StartedIndex = INDEX_NONE;
		int32 EndedIndex = INDEX_NONE;
		int32 Index = 0;
		for (const FCadenceTestOwnerInputRaise& Raise : Server->ServerRaises)
		{
			if (Raise.Action.Get() == Action)
			{
				StartedIndex = (Raise.Event == ETriggerEvent::Started && StartedIndex == INDEX_NONE) ? Index : StartedIndex;
				EndedIndex = (Raise.Event == ETriggerEvent::Completed && EndedIndex == INDEX_NONE) ? Index : EndedIndex;
				++Index;
			}
		}
		const FPointerRaises Raises = ReadPointerRaises();
		AddInfo(FString::Printf(TEXT("OWNERENDBYTE|%s|press for step %d byte %d|raises:%s"), FFrameTimes::Name(Mode), State->Input.ServerFrame, State->Input.ServerFrameFraction, *Raises.Sequence.Left(400)));
		if (!TestTrue(TEXT("the server's frame end was pinned down, and the press, the release and six frames past them ran, within 1500 ticks"), State->FramesAfter >= 6)
			|| !TestTrue(TEXT("the frame after the press ended in the press's byte, as predicted"), State->bEndFellInPressByte))
		{
			return;
		}
		TestTrue(TEXT("Cadence took the press and the release to schedule"), State->bAccepted);
		TestTrue(FString::Printf(TEXT("the release is raised after the press it ends (%s)"), *Raises.Sequence.Left(400)), StartedIndex != INDEX_NONE && EndedIndex != INDEX_NONE && StartedIndex < EndedIndex);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
